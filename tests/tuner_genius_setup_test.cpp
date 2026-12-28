// The Tuner Genius XL setup window against an in-memory tuner that answers
// through the connection's command writer. No socket is involved. The replies
// are in the form a TGXL with firmware 1.2.44 gave.
#include "TestSettingsProfile.h"
#include "core/TgxlConnection.h"
#include "gui/CanonMessageBox.h"
#include "gui/TunerGeniusSetupDialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QLoggingCategory>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTest>
#include <QTimer>

#include <cstdio>

namespace AetherSDR {
struct PeripheralConnectionTestAccess {
    static void attach(TgxlConnection& link, std::function<void(const QByteArray&)> writer)
    {
        link.m_commandWriter = std::move(writer);
    }
    static void line(TgxlConnection& link, const QString& text) { link.processLine(text); }
    static void connectLink(TgxlConnection& link)
    {
        link.beginAttempt();
        link.processLine(QStringLiteral("V1.2.44"));
        link.m_pollTimer.stop(); // the test decides what is sent
    }
    static void drop(TgxlConnection& link) { link.onDisconnected(); }
    static bool reconnects(const TgxlConnection& link) { return link.reconnectAllowed(); }
    static void aimAt(TgxlConnection& link, const QString& host) { link.beginAttemptAt(host, 9010); }
    static void aimAtAlternate(TgxlConnection& link, const QString& host) { link.beginAlternateAttemptAt(host, 9010); }
    static void sendNothing(TgxlConnection& link) { link.m_connectTransport = [](const QString&, quint16) {}; }
    static void recordDials(TgxlConnection& link, QStringList& dials)
    {
        link.m_connectTransport = [&dials](const QString& host, quint16 port) {
            dials.append(QStringLiteral("%1:%2").arg(host).arg(port));
        };
        link.m_reconnectTimer.setInterval(1);
    }
};
}

using namespace AetherSDR;
using Access = PeripheralConnectionTestAccess;

namespace {
int failures = 0;
#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    ++failures; } } while (false)

struct FakeTuner {
    TgxlConnection& link;
    TunerGeniusSetupDialog::Records records;
    QStringList writes;
    QStringList reads;
    QString refuse;                                 // this command object is refused
    QString failRead;
    QString status{QStringLiteral("pttA=0 pttB=0 tuning=0")};   // empty: not answered
    QString ignore;                                 // this field does not stick
    bool restartOnSave{true};
    bool answerSave{true};
    std::function<void(const QString&)> onWrite;    // runs before a write is answered

    explicit FakeTuner(TgxlConnection& l, bool oneByThree = false) : link(l)
    {
        add(QStringLiteral("info serial=000001-1 version=1.2.44 nickname=Tuner_Genius_XL")
            + (oneByThree ? QStringLiteral(" 3way=1") : QString()));
        add("setup nickname=Tuner_Genius_XL code= backlight=128 bypass1=0 bypass2=0 tuneptt1=1 tuneptt2=1 "
            "dimtimeout=1200 dimlevel=50 tunemethod=0");
        add("ifconf dhcp=1 ip=192.0.2.5 netmask=255.255.255.0 gateway=192.0.2.1");
        add("ag active=0 serial=");
        add("pgxl active=0 serial= bind=0");
        for (int i = 1; i <= 2; ++i) {
            add(QStringLiteral("band ch=%1 id=2 bypass=0 bypass_start=0.00 bypass_stop=0.00 min_swr=1.25").arg(i));
            add(QStringLiteral("catradio ch=%1 active=0 type=None baud=4800 control=8N2 civ=0").arg(i));
            add(QStringLiteral("lan ch=%1 active=0 serial=").arg(i));
            add(QStringLiteral("flexradio ch=%1 active=1 serial=1111-2222 antenna=ANT%1 source=LAN").arg(i));
        }
        Access::attach(link, [this](const QByteArray& bytes) {
            const QString text = QString::fromUtf8(bytes).trimmed();
            QTimer::singleShot(0, &link, [this, text]() { answer(text); });
        });
        Access::connectLink(link);
    }
    void add(const QString& line)
    {
        const auto [key, fields] = TunerGeniusSetupDialog::parseRecord(line);
        records.insert(key, fields);
    }
    void reply(const QString& seq, const QString& code, const QString& body)
    {
        Access::line(link, QStringLiteral("R%1|%2|%3").arg(seq, code, body));
    }
    QString text(const QString& key) const
    {
        QString line = key.section(' ', 0, 0);
        if (key.contains(' ')) {
            line += " ch=" + key.section(' ', 1, 1);
        }
        if (key.count(' ') > 1) {
            line += " id=" + key.section(' ', 2, 2);
        }
        const auto fields = records.value(key);
        for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
            line += QStringLiteral(" %1=%2").arg(it.key(), it.value());
        }
        return line;
    }
    void answer(const QString& line)
    {
        const QString seq = line.section('|', 0, 0).mid(1);
        const QString command = line.section('|', 1);
        const QString object = command.section(' ', 0, 0);
        const QString verb = command.section(' ', 1, 1);
        if (object == "info" || verb == "read" || verb == "get" || verb == "list") {
            if (object == "antenna") return;
            reads.append(command);
            if (command == failRead) {
                reply(seq, "20", {});
            } else if (object == "band" || command == "lan read") { // `lan` has no closing line
                for (auto it = records.cbegin(); it != records.cend(); ++it) {
                    if (it.key().startsWith(object + ' ')) reply(seq, "0", text(it.key()));
                }
                if (object == "band") reply(seq, "0", {});
            } else if (verb == "list" && object != "flexradio") {
                reply(seq, "0", {});
            } else if (verb == "list") {
                reply(seq, "0", "radio serial=1111-2222 nickname=Shack_Flex callsign=N0CALL");
                reply(seq, "0", {});
            } else {
                reply(seq, "0", text(command.contains("ch=") ? object + ' ' + command.section('=', 1) : object));
            }
            return;
        }
        if (command == "status") {
            if (!status.isEmpty()) Access::line(link, QStringLiteral("S%1|status %2").arg(seq, status));
            return;
        }
        writes.append(command);
        if (onWrite) onWrite(command);
        if (object == refuse) {
            reply(seq, "20", {});
            return;
        }
        if (command == "save") {
            if (answerSave) reply(seq, "0", {});
            if (restartOnSave) restart();
            return;
        }
        const auto [key, fields] = TunerGeniusSetupDialog::parseRecord(object + ' ' + command.section(' ', 2));
        for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
            if (it.key() != ignore) records[key][it.key()] = it.value();
        }
        reply(seq, "0", object == "ifconf" ? "1" : "");
    }
    void restart()
    {
        Access::drop(link);
        QTimer::singleShot(20, &link, [this]() { Access::connectLink(link); });
    }
};

struct Fixture {
    TgxlConnection link;
    FakeTuner tuner;
    QPointer<TunerGeniusSetupDialog> dialog;

    explicit Fixture(bool oneByThree = false) : tuner(link, oneByThree)
    {
        QTest::qWait(1); // the handshake's own requests
        tuner.reads.clear();
        dialog = new TunerGeniusSetupDialog(&link);
        dialog->show();
        CHECK(settle());
    }
    ~Fixture() { delete dialog; }
    template <typename W> W* find(const char* name) const { return dialog->findChild<W*>(name); }
    QString status() const { return find<QLabel>("tgSetupStatus")->text(); }
    bool settle() const { return waitFor("read"); }
    bool waitFor(const char* text, int ms = 4000) const
    {
        return QTest::qWaitFor([&]() {
            return find<QPushButton>("tgSetupReload")->isEnabled()
                && find<QLabel>("tgSetupStatus")->text().contains(QLatin1String(text));
        }, ms);
    }
    void apply() const { find<QPushButton>("tgSetupApply")->click(); }
    bool canApply() const { return find<QPushButton>("tgSetupApply")->isEnabled(); }
    void choose(const char* name, const char* value) const
    {
        auto* box = find<QComboBox>(name);
        CHECK(box->findData(QString::fromLatin1(value)) >= 0);
        box->setCurrentIndex(box->findData(QString::fromLatin1(value)));
    }
    void answerQuestion(const QString& label) const
    {
        QTimer::singleShot(0, dialog.data(), [this, label]() {
            auto* box = dialog->findChild<CanonMessageBox*>();
            CHECK(box);
            if (!box) return;
            for (auto* button : box->findChildren<QPushButton*>()) {
                if (button->text() == label) {
                    button->click();
                    return;
                }
            }
            CHECK(false);
            box->reject();
        });
    }
};

void testPure()
{
    using Dialog = TunerGeniusSetupDialog;
    const auto cat = Dialog::parseRecord("catradio ch=2 active=0 type=None civ=0");
    CHECK(cat.first == "catradio 2" && cat.second.value("type") == "None" && !cat.second.contains("ch"));
    CHECK(Dialog::parseRecord("setup nickname=A code= backlight=9").second.contains("code"));
    // A band row is written by its numbers, so an incomplete one is not used.
    const QString row = "bypass=0 bypass_start=0.00 bypass_stop=0.00 min_swr=1.25";
    CHECK(Dialog::parseRecord("band ch=1 id=2 ant=3 " + row).first == "band 1 2 3");
    CHECK(Dialog::parseRecord("band ch=1 ant=2 " + row).first.isEmpty()
          && Dialog::parseRecord("band id=2 " + row).first.isEmpty()
          && Dialog::parseRecord("band ch=1 id=2 bypass=0").first.isEmpty());
    CHECK(Dialog::parseRecord("").first.isEmpty() && Dialog::parseRecord("fwd=1").first.isEmpty());
    CHECK(Dialog::setCommand("catradio 1", {{"active", "0"}, {"baud", "4800"}},
                             {{"active", "1"}, {"baud", "4800"}}) == "catradio set ch=1 active=1");
    CHECK(Dialog::setCommand("setup", {{"backlight", "9"}, {"code", ""}}, {{"backlight", "8"}, {"code", ""}})
          == "setup set backlight=8 code=");
    CHECK(Dialog::setCommand("setup", {{"code", ""}}, {{"code", ""}}).isEmpty());
}

void testReadAndApply()
{
    Fixture f;
    CHECK(f.tuner.reads == QStringList({"info", "setup read", "ifconf read", "flexradio get ch=1",
        "catradio get ch=1", "ag read", "pgxl get", "band read", "flexradio list", "ag list", "pgxl list",
        "lan list", "flexradio get ch=2", "catradio get ch=2", "lan read"}));
    CHECK(f.tuner.writes.isEmpty() && !f.canApply() && !f.dialog->isModal());
    CHECK(!Access::reconnects(f.link));
    CHECK(f.find<QLabel>("tgSetupInfo")->text().contains("SO2R"));
    CHECK(f.find<QComboBox>("tgSetupPort2RadioAntenna")->currentText() == "ANT2");
    CHECK(f.find<QComboBox>("tgSetupPort1Radio")->currentText().contains("Shack Flex"));
    // A control that does not apply is dimmed and says why.
    auto* civ = f.find<QLineEdit>("tgSetupPort1Civ");
    CHECK(!civ->isEnabled() && !civ->accessibleDescription().isEmpty());

    f.find<QLineEdit>("tgSetupName")->setText("Shack tuner");
    f.find<QCheckBox>("tgSetupPort1RxBypass")->setChecked(true);
    f.choose("tgSetupPort1Ptt", "RCA");
    CHECK(f.canApply() && f.status().contains("not applied"));
    f.apply();
    CHECK(f.waitFor("saved and read back"));
    // A field whose meaning is not known (tunemethod) is never sent.
    CHECK(f.tuner.writes == QStringList({"flexradio set ch=1 source=RCA",
        "setup set backlight=128 bypass1=1 bypass2=0 code= dimlevel=50 dimtimeout=1200 nickname=Shack_tuner tuneptt1=1 tuneptt2=1", "save"}));
    CHECK(f.find<QLineEdit>("tgSetupName")->text() == "Shack tuner" && !f.canApply());
    CHECK(!Access::reconnects(f.link)); // the restart is over
}

void testCat()
{
    Fixture f;
    f.find<QCheckBox>("tgSetupPort2Cat")->setChecked(true);
    CHECK(!f.canApply() && f.status().contains("radio type on Port B"));
    f.choose("tgSetupPort2Type", "ICOM");
    f.find<QLineEdit>("tgSetupPort2Civ")->setText("9G");
    CHECK(!f.canApply() && f.status().contains("CI-V"));
    f.find<QLineEdit>("tgSetupPort2Civ")->setText("94");
    f.choose("tgSetupPort2Baud", "19200");
    f.find<QCheckBox>("tgSetupPort2Flex")->setChecked(false);
    f.apply();
    CHECK(f.waitFor("saved and read back"));
    CHECK(f.tuner.writes == QStringList({"catradio set ch=2 active=1 baud=19200 civ=94 type=ICOM",
                                          "flexradio set ch=2 active=0", "save"}));
}

void testCivSpelling()
{
    // The tuner may write an address its own way; that is still the same one.
    Fixture f;
    f.tuner.onWrite = [&f](const QString& command) {
        if (command == "save") f.tuner.records["catradio 1"]["civ"] = "A";
    };
    f.find<QCheckBox>("tgSetupPort1Cat")->setChecked(true);
    f.choose("tgSetupPort1Type", "ICOM");
    f.find<QLineEdit>("tgSetupPort1Civ")->setText("0a");
    f.apply();
    CHECK(f.waitFor("saved and read back"));
    CHECK(f.tuner.writes.first().contains("civ=0a"));
    f.find<QLineEdit>("tgSetupPort1Civ")->setText("0A");
    CHECK(!f.canApply());
    f.find<QLineEdit>("tgSetupPort1Civ")->setText("0B");
    CHECK(f.canApply());
}

void testStatusFollowsEdits()
{
    Fixture f;
    auto* cat = f.find<QCheckBox>("tgSetupPort2Cat");
    cat->setChecked(true);
    CHECK(f.status().contains("radio type on Port B"));
    cat->setChecked(false);
    CHECK(f.status() == "No changes to apply.");
    CHECK(f.find<QLabel>("tgSetupStatus")->property("tone").toString().isEmpty());
    // Text from the tuner is never markup.
    CHECK(f.find<QLabel>("tgSetupStatus")->textFormat() == Qt::PlainText
          && f.find<QLabel>("tgSetupInfo")->textFormat() == Qt::PlainText);
}

void testRefusalIsNotSaved()
{
    Fixture f;
    f.tuner.refuse = "setup";
    f.choose("tgSetupPort1Ptt", "RCA");
    f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
    f.apply();
    CHECK(f.waitFor("Nothing was saved"));
    CHECK(f.tuner.writes.size() == 2 && !f.tuner.writes.contains("save"));
    CHECK(f.status().contains("error 0x20") && f.status().contains("may stay in use"));
    CHECK(f.find<QSpinBox>("tgSetupBacklight")->value() == 128); // the tuner's own again

    // The tuner can refuse the save itself.
    f.tuner.refuse = "save";
    f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
    f.apply();
    CHECK(f.waitFor("refused to save"));
    CHECK(!Access::reconnects(f.link));
}

void testSettingsNotKept()
{
    Fixture f;
    f.tuner.ignore = "backlight";
    f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
    f.tuner.onWrite = [&f](const QString& command) {
        if (command == "save") f.tuner.records["setup"]["dimlevel"] = "0"; // reset behind our back
    };
    f.apply();
    CHECK(f.waitFor("did not keep"));
    CHECK(f.status().contains("setup backlight") && f.status().contains("setup dimlevel"));
}

void testTransmit()
{
    Fixture f;
    f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
    for (const char* keyed : {"pttA=1 pttB=0 tuning=0", "pttA=0 pttB=0 tuning=1"}) {
        Access::line(f.link, QStringLiteral("S9|status ") + keyed);
        f.apply();
        CHECK(f.tuner.writes.isEmpty() && f.status().contains("transmitting or tuning"));
        Access::line(f.link, QStringLiteral("S9|status pttA=0 pttB=0 tuning=0"));
    }
    // A status that leaves out Port B does not say that it was released.
    Access::line(f.link, "S9|status pttA=0 pttB=1 tuning=0");
    Access::line(f.link, "S9|status pttA=0 tuning=0");
    f.apply();
    CHECK(f.tuner.writes.isEmpty() && f.status().contains("transmitting or tuning"));
    Access::line(f.link, "S9|status pttA=0 pttB=0 tuning=0");
    // Keyed during Apply: what follows, the save included, is not sent.
    f.tuner.onWrite = [&f](const QString&) { Access::line(f.link, "S9|status pttA=1 pttB=0"); };
    f.apply();
    CHECK(f.waitFor("were not saved"));
    CHECK(f.tuner.writes.size() == 1 && !f.tuner.writes.contains("save"));
    // The tuner uses that change, so it can still be saved.
    f.tuner.onWrite = nullptr;
    Access::line(f.link, "S9|status pttA=0 pttB=0 tuning=0");
    CHECK(f.status().contains("not confirmed as saved") && f.canApply());
    f.apply();
    CHECK(f.waitFor("saved and read back") && f.tuner.writes.last() == "save");
}

void testKeyedBeforeOpening()
{
    // The window opens on a tune already running, or before the tuner has said.
    for (const char* status : {"pttA=0 pttB=0 tuning=1", "pttA=0 pttB=0", "tuning=0", "pttA=0 tuning=0", ""}) {
        TgxlConnection link;
        FakeTuner tuner(link);
        tuner.status = status;
        QTest::qWait(1);
        TunerGeniusSetupDialog dialog(&link);
        dialog.show();
        auto* apply = dialog.findChild<QPushButton*>("tgSetupApply");
        auto* backlight = dialog.findChild<QSpinBox*>("tgSetupBacklight");
        CHECK(QTest::qWaitFor([&]() { return backlight->isEnabled(); }, 4000));
        backlight->setValue(5);
        CHECK(apply->isEnabled());
        apply->click();
        QTest::qWait(5);
        CHECK(tuner.writes.isEmpty());
        CHECK(dialog.findChild<QLabel*>("tgSetupStatus")->text().contains("transmitting or tuning"));
        Access::line(link, "S9|status pttA=0 pttB=0 tuning=0");
        apply->click();
        CHECK(QTest::qWaitFor([&]() { return tuner.writes.contains("save"); }, 1000));
        // What one connection reported says nothing about the next.
        Access::drop(link);
        CHECK(!link.isKeyed());
    }
}

void testNetwork()
{
    Fixture f;
    f.find<QCheckBox>("tgSetupDhcp")->setChecked(false);
    // Qt would read the short form as 192.0.0.2, which nobody typed.
    for (const char* field : {"tgSetupAddress", "tgSetupNetmask", "tgSetupGateway"}) {
        auto* line = f.find<QLineEdit>(field);
        const QString before = line->text();
        line->setText("192.0.2");
        CHECK(!f.canApply() && f.status().contains("not a valid IPv4 address"));
        line->setText(before);
        CHECK(f.canApply());
    }
    f.find<QLineEdit>("tgSetupAddress")->setText("nowhere");
    CHECK(!f.canApply() && f.status().contains("IP address"));
    f.find<QLineEdit>("tgSetupAddress")->setText("192.0.2.9");
    f.find<QLineEdit>("tgSetupAuthCode")->setText("a b");
    CHECK(!f.canApply() && f.status().contains("access code"));
    f.find<QLineEdit>("tgSetupAuthCode")->setText("1234");
    f.answerQuestion("Cancel");
    f.apply();
    CHECK(f.tuner.writes.isEmpty() && f.canApply());
    f.answerQuestion("Apply");
    f.apply();
    CHECK(f.waitFor("saved and read back"));
    CHECK(f.tuner.writes.size() == 3 && f.tuner.writes.at(0).contains("code=1234")
          && f.tuner.writes.at(1) == "ifconf set dhcp=0 gateway=192.0.2.1 ip=192.0.2.9 netmask=255.255.255.0"
          && f.tuner.writes.at(2) == "save");
    CHECK(f.status().contains("Peripherals"));
}

void testAnotherTunerAfterSave()
{
    Fixture f;
    f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
    f.tuner.onWrite = [&f](const QString& command) {
        if (command == "save") {
            f.tuner.records["info"]["serial"] = "000002-1";
            f.tuner.records["setup"]["backlight"] = "77";
        }
    };
    f.apply();
    CHECK(f.waitFor("Settings read"));
    CHECK(!f.status().contains("did not keep") && !f.status().contains("saved"));
}

void testRestartWindow()
{
    // Reconnecting for a restart holds although automatic reconnecting is off,
    // but only for that tuner's address and until the operator disconnects.
    TgxlConnection link;
    Access::sendNothing(link);
    Access::attach(link, [](const QByteArray&) {});
    Access::aimAt(link, "192.0.2.5");
    Access::line(link, "V1.2.44");
    CHECK(!Access::reconnects(link));
    link.expectRestart();
    Access::drop(link);
    CHECK(Access::reconnects(link));
    Access::aimAt(link, "192.0.2.5"); // a retry that failed
    CHECK(Access::reconnects(link));
    Access::aimAt(link, "192.0.2.6");
    CHECK(!Access::reconnects(link));
    Access::aimAt(link, "192.0.2.5");
    link.disconnect();
    CHECK(!Access::reconnects(link));
}

void testRestartAtAlternateAddress()
{
    // The saved address did not answer and the tuner was reached at another.
    // Only that one is tried for the restart; the saved one is kept for later.
    TgxlConnection link;
    QStringList dials;
    Access::recordDials(link, dials);
    Access::attach(link, [](const QByteArray&) {});
    Access::aimAt(link, "192.0.2.6");
    Access::aimAtAlternate(link, "192.0.2.5");
    Access::line(link, "V1.2.44");
    link.expectRestart();
    for (int attempt = 1; attempt <= 2; ++attempt) { // the first retry fails
        Access::drop(link);
        CHECK(QTest::qWaitFor([&]() { return dials.size() == attempt; }, 1000));
        CHECK(dials.last() == "192.0.2.5:9010" && link.reconnectHost() == "192.0.2.6");
    }
    link.setAutoReconnect(true);
    link.cancelRestart();
    Access::drop(link);
    CHECK(QTest::qWaitFor([&]() { return dials.size() == 3; }, 1000));
    CHECK(dials.last() == "192.0.2.6:9010");
}

void testUnansweredSave()
{
    // The tuner uses the setting but never says it saved it: not a success,
    // not after a reload either, and Apply can save again.
    Fixture f;
    f.tuner.restartOnSave = false;
    f.tuner.answerSave = false;
    f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
    f.apply();
    CHECK(f.waitFor("not confirmed", 6000));
    f.find<QPushButton>("tgSetupReload")->click();
    CHECK(f.waitFor("not confirmed as saved"));
    CHECK(f.find<QSpinBox>("tgSetupBacklight")->value() == 5 && !f.status().contains("read back"));
    f.tuner.answerSave = true;
    f.tuner.writes.clear();
    f.apply();
    CHECK(f.waitFor("saved and read back"));
    CHECK(f.tuner.writes == QStringList{"save"} && !f.canApply());
}

void testLateRestart()
{
    // The tuner answers, is read back, and only then restarts without the change.
    Fixture f;
    f.tuner.restartOnSave = false;
    f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
    f.apply();
    CHECK(f.waitFor("saved and read back"));
    f.tuner.records["setup"]["backlight"] = "128";
    f.tuner.restart();
    CHECK(f.status().contains("disconnected to restart"));
    CHECK(f.waitFor("did not keep"));
    CHECK(f.status().contains("setup backlight"));
}

void testNoRestart()
{
    // A save that does not restart the tuner is read back all the same.
    Fixture f;
    f.tuner.restartOnSave = false;
    f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
    f.apply();
    CHECK(f.waitFor("saved and read back"));
    // A disconnect the operator asks for is not taken for the restart.
    f.link.disconnect();
    CHECK(f.status() == "Tuner disconnected.");
}

void testOneByThree()
{
    Fixture f(true);
    CHECK(!f.tuner.reads.contains("flexradio get ch=2") && f.find<QLabel>("tgSetupInfo")->text().contains("1x3"));
    for (const char* id : {"tgSetupPort2RxBypass", "tgSetupPort2TunePtt"}) {
        CHECK(f.find<QCheckBox>(id)->isHidden() && !f.find<QCheckBox>("tgSetupPort1RxBypass")->isHidden());
    }
    CHECK(f.find<QComboBox>("tgSetupPort2Radio")->parentWidget()->isHidden());
}

void testUnread()
{
    Fixture f;
    f.tuner.failRead = "catradio get ch=1";
    f.find<QPushButton>("tgSetupReload")->click();
    CHECK(f.waitFor("Could not read"));
    CHECK(f.status().contains("catradio get ch=1"));
    f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
    f.apply();
    CHECK(QTest::qWaitFor([&]() { return f.tuner.writes.contains("save"); }, 1000));
    CHECK(f.tuner.writes.size() == 2 && f.tuner.writes.first().startsWith("setup set")); // no guess at the rest
}

void testClosing()
{
    {
        Fixture f;
        f.find<QSpinBox>("tgSetupBacklight")->setValue(5);
        f.tuner.onWrite = [&f](const QString& command) {
            if (command != "save") {
                f.dialog->close();
                CHECK(f.dialog->isVisible());
            }
        };
        f.apply();
        CHECK(QTest::qWaitFor([&]() { return f.dialog.isNull(); }, 3000));
        CHECK(f.tuner.writes.contains("save"));
    }
    Fixture f;
    Access::drop(f.link);
    CHECK(!f.canApply() && f.status().contains("disconnected"));
}

void testRequests()
{
    TgxlConnection link;
    QStringList sent;
    Access::attach(link, [&sent](const QByteArray& b) { sent.append(QString::fromUtf8(b)); });
    int calls = 0;
    int code = 0;
    const auto reply = [&](int c, const QStringList&) { ++calls; code = c; };
    link.requestConfig("setup read", false, &link, reply);
    QTest::qWait(1);
    CHECK(sent.isEmpty() && calls == 1 && code == TgxlConnection::kConfigNoReply); // not connected
    Access::connectLink(link);
    sent.clear();
    link.requestConfig("setup set nickname=a\nC1|save", false, &link, reply);
    QTest::qWait(1);
    CHECK(sent.isEmpty() && calls == 2);
    // Zero is success, so a status that cannot be read is not one.
    for (const char* bad : {"zz", "", "1FFFFFFFF"}) {
        link.requestConfig("setup read", false, &link, reply);
        const QString seq = sent.takeLast().section('|', 0, 0).mid(1);
        Access::line(link, QStringLiteral("R%1|%2|setup code=").arg(seq, QLatin1String(bad)));
        CHECK(code == TgxlConnection::kConfigBadReply);
    }
    CHECK(calls == 5);
    // A configuration reply is not the tuner's status, and the access code it
    // or the command carries is not logged.
    QSignalSpy status(&link, &TgxlConnection::statusUpdated);
    static QString logged;
    QLoggingCategory::setFilterRules(QStringLiteral("aether.tuner.debug=true"));
    const auto previous = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& text) {
        logged += text + QLatin1Char('\n');
    });
    link.requestConfig("setup set nickname=a code=s3cret", false, &link, reply);
    const QString answered = sent.takeLast().section('|', 0, 0).mid(1);
    Access::line(link, QStringLiteral("R%1|0|setup code=s3cret bypass1=1").arg(answered));
    qInstallMessageHandler(previous);
    CHECK(calls == 6 && code == 0 && status.isEmpty());
    // Nor is one that comes after its request was given up on.
    Access::line(link, QStringLiteral("R%1|0|setup code=s3cret bypass1=1").arg(answered));
    CHECK(calls == 6 && status.isEmpty());
    CHECK(logged.contains("setup set") && !logged.contains("s3cret"));
    // A list that never ends is given up on.
    link.requestConfig("flexradio list", true, &link, reply);
    const QString endless = sent.takeLast().section('|', 0, 0).mid(1);
    for (int i = 0; i < 256; ++i) {
        Access::line(link, QStringLiteral("R%1|0|radio serial=%2").arg(endless).arg(i));
    }
    CHECK(calls == 6);
    Access::line(link, QStringLiteral("R%1|0|radio serial=256").arg(endless));
    CHECK(calls == 7 && code == TgxlConnection::kConfigBadReply);
    link.requestConfig("setup read", false, &link, reply);
    Access::drop(link);
    CHECK(calls == 8 && code == TgxlConnection::kConfigNoReply);
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("tuner-genius-setup"));
    QApplication app(argc, argv);
    testPure();
    testReadAndApply();
    testCat();
    testCivSpelling();
    testStatusFollowsEdits();
    testRefusalIsNotSaved();
    testSettingsNotKept();
    testTransmit();
    testKeyedBeforeOpening();
    testNetwork();
    testAnotherTunerAfterSave();
    testNoRestart();
    testRestartWindow();
    testRestartAtAlternateAddress();
    testLateRestart();
    testUnansweredSave();
    testOneByThree();
    testUnread();
    testClosing();
    testRequests();
    if (failures == 0) {
        std::puts("tuner_genius_setup_test: all checks passed");
    }
    return failures == 0 ? 0 : 1;
}
