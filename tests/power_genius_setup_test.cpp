// The Power Genius XL setup window against an in-memory amplifier that answers
// through the connection's command writer. No socket is involved. The replies
// are those of a PGXL on firmware 3.9.9, with the addresses and serial changed.
#include "TestSettingsProfile.h"
#include "core/PgxlConnection.h"
#include "gui/CanonMessageBox.h"
#include "gui/PowerGeniusSetupDialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTest>
#include <QTimer>

#include <cstdio>

namespace AetherSDR {
struct PeripheralConnectionTestAccess {
    static void attach(PgxlConnection& conn, std::function<void(const QByteArray&)> writer)
    {
        conn.m_connectTransport = [](const QString&, quint16) {};
        conn.m_commandWriter = std::move(writer);
    }
    static void receive(PgxlConnection& conn, const QByteArray& bytes) { conn.processBytes(bytes); }
    static void drop(PgxlConnection& conn) { conn.onDisconnected(); }
};
}

using namespace AetherSDR;
using Access = PeripheralConnectionTestAccess;

namespace {
int failures = 0;
#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    ++failures; } } while (false)

struct FakeAmplifier {
    PgxlConnection& conn;
    PowerGeniusSetupDialog::Records records;
    PowerGeniusSetupDialog::Records unsaved; // reported only once `save` stores them
    QStringList writes;
    QString refuse;            // a write starting with this is refused
    bool ignoreWrites{false};
    bool silentSave{false};
    std::function<void(const QString&)> onWrite;

    explicit FakeAmplifier(PgxlConnection& c) : conn(c)
    {
        add("info", "serial=1-2/3-4  version=3.9.9 protocol=1.0 mains=240");
        add("status", "state=STANDBY bandA=0 bandB=0 bsrcA=FLEX bsrcB=FLEX fwd=30.0 swr=-60.0"
                      " biasA=RADIO_AB biasB=RADIO_AB fanmode=STANDARD meffa=ACTIVE antA=0 ants=000");
        add("setup", "ledintens=100 txdelay=16 inactivity-timeout=0 nickname=PowerGenius_XL authcode="
                     " ants=000000000 ant1name= ant2name= ant3name=");
        add("ifconf", "address=192.0.2.2 netmask=0.0.0.0 gateway=0.0.0.0 dhcp=true dhcpstatus=true"
                      " address-status=192.0.2.2 netmask-status=255.255.255.0 gateway-status=192.0.2.1");
        for (const char* port : {"A", "B"}) {
            add(QStringLiteral("catradio %1").arg(port), "type=None baud=9600 parity=N stopbits=1 civ=0 active=0");
            add(QStringLiteral("flexradio %1").arg(port),
                QStringLiteral("serial= txant=ANT%1 ptt=LAN active=0").arg(*port == 'A' ? 1 : 2));
        }
        Access::attach(conn, [this](const QByteArray& bytes) {
            const QString text = QString::fromUtf8(bytes).trimmed();
            QTimer::singleShot(0, &conn, [this, text]() { answer(text); });
        });
        connect();
    }
    void connect()
    {
        conn.connectToPgxl(QStringLiteral("192.0.2.2"));
        Access::receive(conn, "V3.9.9\n");
    }
    void add(const QString& key, const QString& body)
    {
        records.insert(key, PgxlConnection::parseFields(body));
    }
    void reply(const QString& seq, const QString& code, const QString& body)
    {
        Access::receive(conn, QStringLiteral("R%1|%2|%3\n").arg(seq, code, body).toUtf8());
    }
    void answer(const QString& line)
    {
        const QString seq = line.section('|', 0, 0).mid(1);
        const QString command = line.section('|', 1);
        const QString object = command.section(' ', 0, 0);
        const auto fields = PgxlConnection::parseFields(command);
        const bool read = command == "info" || command == "status" || command.endsWith(" read")
            || fields.contains("read");
        if (read) {
            const QString port = fields.value("read");
            const auto record = records.value(port.isEmpty() ? object : object + ' ' + port);
            QStringList body;
            for (auto it = record.cbegin(); it != record.cend(); ++it) {
                body.append(it.key() + '=' + it.value());
            }
            reply(seq, "0", body.join(' '));
            return;
        }
        writes.append(command);
        if (onWrite) {
            onWrite(command);
        }
        if (!refuse.isEmpty() && command.startsWith(refuse)) {
            reply(seq, "50000013", {});
            return;
        }
        if (command == "save") {
            for (auto it = unsaved.cbegin(); it != unsaved.cend(); ++it) {
                records[it.key()].insert(it.value());
            }
            if (!silentSave) {
                reply(seq, "0", {});
            }
            return;
        }
        if (!ignoreWrites) {
            const QString port = fields.value("ampslice");
            auto& record = unsaved[port.isEmpty() ? object : object + ' ' + port];
            for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
                if (it.key() == "fanmode") {
                    records["status"][it.key()] = it.value();
                } else if (it.key() == "meffa") {
                    records["status"][it.key()] = it.value() == "AUTO" ? "ACTIVE" : "OFF";
                } else if (it.key() != "ampslice") {
                    record[it.key()] = it.value();
                }
            }
        }
        reply(seq, "0", {});
    }
};

struct Fixture {
    PgxlConnection conn;
    FakeAmplifier amp{conn};
    QPointer<PowerGeniusSetupDialog> dialog;
    bool radioTransmitting{false};

    explicit Fixture(const QString& serial = QStringLiteral("1111-2222-8600-3333"))
    {
        dialog = new PowerGeniusSetupDialog(&conn, [serial]() { return QStringList{serial}; },
                                            [this]() { return radioTransmitting; });
        dialog->show();
        CHECK(settle());
    }
    ~Fixture() { delete dialog; }
    template <typename W> W* find(const char* name) const { return dialog->findChild<W*>(name); }
    QString status() const { return find<QLabel>("pgxlSetupStatus")->text(); }
    bool canSave() const { return find<QPushButton>("pgxlSetupSave")->isEnabled(); }
    bool settle() const
    {
        return QTest::qWaitFor([this]() {
            return find<QPushButton>("pgxlSetupReload")->isEnabled();
        }, 6000);
    }
    // Click Save and answer the question with `label`.
    void save(const QString& label = QStringLiteral("Apply and Restart"),
              std::function<void()> before = {}) const
    {
        QTimer::singleShot(0, dialog.data(), [this, label, before]() {
            auto* box = dialog->findChild<CanonMessageBox*>();
            CHECK(box);
            if (!box) return;
            if (before) before();
            for (auto* button : box->findChildren<QPushButton*>()) {
                if (button->text() == label) {
                    button->click();
                    return;
                }
            }
            CHECK(false);
            box->reject();
        });
        find<QPushButton>("pgxlSetupSave")->click();
        if (dialog) CHECK(settle());
    }
};

void testReading()
{
    Fixture f;
    CHECK(f.find<QLineEdit>("pgxlSetupName")->text() == "PowerGenius XL");
    CHECK(f.find<QSpinBox>("pgxlSetupLed")->value() == 100);
    CHECK(f.find<QCheckBox>("pgxlSetupMeffa")->isChecked());
    CHECK(f.find<QCheckBox>("pgxlSetupDhcp")->isChecked());
    CHECK(f.find<QLineEdit>("pgxlSetupNetmask")->text() == "255.255.255.0"); // the lease
    CHECK(!f.find<QLineEdit>("pgxlSetupNetmask")->isEnabled());
    CHECK(f.find<QComboBox>("pgxlSetupAntennaB")->currentText() == "ANT2");
    CHECK(f.find<QComboBox>("pgxlSetupSerialA")->currentText().isEmpty());
    CHECK(f.find<QComboBox>("pgxlSetupSerialA")->findText("1111-2222-8600-3333") >= 0);
    CHECK(f.canSave());
    CHECK(f.amp.writes.isEmpty());
    // The serial of a radio that is not a FlexRadio is not offered.
    Fixture other(QStringLiteral("00:1c:c0:a2:13:dd"));
    CHECK(other.find<QComboBox>("pgxlSetupSerialA")->count() == 0);
}

void testSaveAndRestart()
{
    Fixture f;
    f.find<QCheckBox>("pgxlSetupFlexEnabledA")->setChecked(true);
    CHECK(!f.canSave()); // no serial number yet
    f.find<QComboBox>("pgxlSetupSerialA")->setEditText("1111-2222-8600-3333");
    CHECK(f.canSave());
    f.find<QLineEdit>("pgxlSetupName")->setText("Shack amp|x=1");
    f.save();
    CHECK(f.amp.writes == QStringList({
        "catradio ampslice=A active=0 type=None baud=9600 parity=N stopbits=1 civ=0",
        "catradio ampslice=B active=0 type=None baud=9600 parity=N stopbits=1 civ=0",
        "flexradio ampslice=A serial=1111-2222-8600-3333 txant=ANT1 ptt=LAN active=1",
        "flexradio ampslice=B serial= txant=ANT2 ptt=LAN active=0",
        "setup nickname=Shack_ampx1 meffa=AUTO ledintens=100 fanmode=STANDARD authcode=",
        "ifconf address=192.0.2.2 netmask=0.0.0.0 gateway=0.0.0.0 dhcp=true",
        "save"}));
    CHECK(f.status().contains("restarting"));
    CHECK(!f.canSave());
    Access::drop(f.conn);
    CHECK(f.status().contains("restarting"));
    f.amp.connect();
    CHECK(f.settle());
    CHECK(f.status() == "Settings saved. The amplifier reconnected and kept them.");
    // The check is made once.
    f.find<QPushButton>("pgxlSetupReload")->click();
    CHECK(f.settle());
    CHECK(f.status() == "Settings read from the amplifier.");
}

void testLostAfterRestart()
{
    Fixture f;
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.save();
    f.amp.records["setup"]["ledintens"] = "100";
    Access::drop(f.conn);
    f.amp.connect();
    CHECK(f.settle());
    CHECK(f.status().contains("did not keep: setup ledintens"));
}

// "Settings saved" is shown only for the amplifier that was asked, once it is back.
void testUncheckedIsNotReportedAsSaved()
{
    Fixture f;
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.save();
    f.find<QPushButton>("pgxlSetupReload")->click(); // before it restarts
    CHECK(f.settle());
    CHECK(f.status().contains("has not restarted"));
    f.amp.records["info"]["serial"] = "5-6/7-8";
    Access::drop(f.conn);
    f.amp.connect();
    CHECK(f.settle());
    CHECK(f.status().contains("They were not checked"));
}

void testUnconfirmedSaveIsNotReportedAsSaved()
{
    Fixture f;
    f.amp.silentSave = true;
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.save();
    Access::drop(f.conn);
    f.amp.connect();
    CHECK(f.settle());
    CHECK(f.status().contains("did not confirm"));
}

// A half-read port must not be written: the blanks would switch it off.
void testIncompleteRecordIsNotWritten()
{
    Fixture f;
    f.amp.records["flexradio A"].remove("active");
    f.find<QPushButton>("pgxlSetupReload")->click();
    CHECK(f.settle());
    CHECK(f.status().contains("Could not read: flexradio A"));
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.save();
    CHECK(f.amp.writes.last() == "save");
    CHECK(f.amp.writes.filter("flexradio ampslice=A").isEmpty());
}

void testCat()
{
    Fixture f;
    f.find<QCheckBox>("pgxlSetupCatEnabledA")->setChecked(true);
    CHECK(!f.canSave()); // no radio type yet
    f.find<QComboBox>("pgxlSetupCatTypeA")->setCurrentText("Icom");
    f.find<QLineEdit>("pgxlSetupCivA")->setText("94");
    f.save();
    CHECK(f.amp.writes.contains(
        "catradio ampslice=A active=1 type=Icom baud=9600 parity=N stopbits=1 civ=94"));
}

void testSaveWithoutChanges()
{
    Fixture f;
    f.save("Cancel");
    CHECK(f.amp.writes.isEmpty());
    f.save();
    CHECK(f.amp.writes.last() == "save");
}

void testRefusalIsNotSaved()
{
    Fixture f;
    f.amp.refuse = "setup";
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.save();
    CHECK(!f.amp.writes.contains("save"));
    CHECK(f.status().contains("refused the change to setup"));
    CHECK(f.status().contains("Nothing was saved"));
    CHECK(f.find<QSpinBox>("pgxlSetupLed")->value() == 100);
}

void testIgnoredWriteIsReported()
{
    Fixture f;
    f.amp.ignoreWrites = true;
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.save();
    Access::drop(f.conn);
    f.amp.connect();
    CHECK(f.settle());
    CHECK(f.status().contains("did not keep: setup ledintens"));
}

void testNetworkGoesLast()
{
    Fixture f;
    f.find<QCheckBox>("pgxlSetupDhcp")->setChecked(false);
    CHECK(f.canSave());
    f.find<QLineEdit>("pgxlSetupAddress")->setText("192.0.2");
    CHECK(!f.canSave());
    f.find<QLineEdit>("pgxlSetupAddress")->setText("192.0.2.010"); // octal to Qt
    CHECK(!f.canSave());
    f.find<QLineEdit>("pgxlSetupAddress")->setText("192.0.2.9");
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.save();
    CHECK(f.amp.writes.mid(f.amp.writes.size() - 2) == QStringList({
        "ifconf address=192.0.2.9 netmask=255.255.255.0 gateway=192.0.2.1 dhcp=false", "save"}));
}

void testTransmit()
{
    Fixture f;
    f.conn.setTransmitting(true);
    f.find<QPushButton>("pgxlSetupSave")->click();
    CHECK(f.amp.writes.isEmpty());
    CHECK(f.status().contains("transmitting"));
    f.conn.setTransmitting(false);
    f.radioTransmitting = true; // through the amplifier in STANDBY
    f.find<QPushButton>("pgxlSetupSave")->click();
    CHECK(f.amp.writes.isEmpty());
    f.radioTransmitting = false;
    // Keyed by the first write: neither the next one nor `save` goes out.
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.find<QComboBox>("pgxlSetupSerialB")->setEditText("1111-2222-8600-3333");
    f.amp.onWrite = [&f](const QString&) { f.conn.setTransmitting(true); };
    f.save();
    CHECK(f.amp.writes.size() == 1);
    CHECK(f.status().contains("started transmitting"));
}

void testLinkChanges()
{
    Fixture f;
    // Another connection by the time the question is answered: nothing is sent.
    f.save("Apply and Restart", [&f]() {
        Access::drop(f.conn);
        f.amp.connect();
        CHECK(f.settle()); // read again, so only the guard on the answer is left
    });
    CHECK(f.amp.writes.isEmpty());
    CHECK(f.status().contains("Nothing was sent"));
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.amp.onWrite = [&f](const QString&) { Access::drop(f.conn); };
    QTimer::singleShot(300, f.dialog.data(), [&f]() {
        CHECK(f.status().contains("may not have been saved"));
        f.amp.connect();
    });
    f.save();
    CHECK(f.amp.writes.size() == 1);
}

void testAccessCode()
{
    Fixture f;
    f.find<QLineEdit>("pgxlSetupAuthCode")->setText("a b");
    CHECK(!f.canSave());
    f.amp.records["setup"]["authcode"] = "1234";
    f.find<QPushButton>("pgxlSetupReload")->click();
    CHECK(f.settle());
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    f.save();
    CHECK(f.amp.writes.contains("setup nickname=PowerGenius_XL meffa=AUTO ledintens=20 fanmode=STANDARD"));
}

void testAppletChangeIsFollowed()
{
    Fixture f;
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    Access::receive(f.conn, "S0|state=STANDBY fanmode=CONTEST meffa=OFF\n");
    CHECK(f.find<QComboBox>("pgxlSetupFan")->currentData() == "CONTEST");
    CHECK(!f.find<QCheckBox>("pgxlSetupMeffa")->isChecked());
    f.save();
    CHECK(f.amp.writes.contains(
        "setup nickname=PowerGenius_XL meffa=OFF ledintens=20 fanmode=CONTEST authcode="));
}

void testCloseWaits()
{
    Fixture f;
    f.amp.onWrite = [&f](const QString& command) {
        if (command != "save") f.dialog->reject();
    };
    f.find<QSpinBox>("pgxlSetupLed")->setValue(20);
    QTimer::singleShot(0, f.dialog.data(), [&f]() {
        for (auto* button : f.dialog->findChild<CanonMessageBox*>()->findChildren<QPushButton*>()) {
            if (button->text() == "Apply and Restart") { button->click(); return; }
        }
    });
    f.find<QPushButton>("pgxlSetupSave")->click();
    CHECK(QTest::qWaitFor([&f]() { return !f.dialog; }, 3000));
    CHECK(f.amp.writes.contains("save"));
}

void testConnectionReplies()
{
    PgxlConnection conn;
    QByteArray sent;
    Access::attach(conn, [&sent](const QByteArray& bytes) { sent = bytes; });
    conn.connectToPgxl(QStringLiteral("192.0.2.2"));
    Access::receive(conn, "V3.9.9\n");
    QSignalSpy statuses(&conn, &PgxlConnection::statusUpdated);
    QList<qint64> codes;
    QString body;
    const auto keep = [&](qint64 code, const QString& text) { codes.append(code); body = text; };
    const auto answer = [&](const char* rest) {
        Access::receive(conn, 'R' + sent.mid(1, sent.indexOf('|') - 1) + rest + '\n');
    };
    conn.requestConfig("flexradio read=A", &conn, keep);
    answer("|0|serial= txant=ANT1");
    CHECK(codes == QList<qint64>({0}) && body == "serial= txant=ANT1");
    CHECK(statuses.isEmpty());
    conn.requestConfig("status", &conn, keep);
    answer("|0|state=TRANSMIT_A");
    CHECK(conn.isTransmitting());
    codes.removeLast();
    conn.requestConfig("x", &conn, keep);
    answer("|50000015|");
    CHECK(codes.last() == 0x50000015);
    conn.requestConfig("x", &conn, keep);
    answer("|what|");
    CHECK(codes.last() == PgxlConnection::kConfigBadReply);
    conn.requestConfig("x", &conn, keep);
    conn.disconnect();
    CHECK(codes.size() == 4 && codes.last() == PgxlConnection::kConfigNoReply);
    conn.connectToPgxl(QStringLiteral("192.0.2.2"));
    Access::receive(conn, "V3.9.9\n");
    sent.clear();
    conn.requestConfig("setup nickname=a\nC9|save", &conn, keep);
    CHECK(sent.isEmpty());
    CHECK(QTest::qWaitFor([&]() { return codes.size() == 5; }, 1000));
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("power-genius-setup"));
    QApplication app(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    testConnectionReplies();
    testReading();
    testSaveAndRestart();
    testLostAfterRestart();
    testUncheckedIsNotReportedAsSaved();
    testUnconfirmedSaveIsNotReportedAsSaved();
    testIncompleteRecordIsNotWritten();
    testCat();
    testSaveWithoutChanges();
    testRefusalIsNotSaved();
    testIgnoredWriteIsReported();
    testNetworkGoesLast();
    testTransmit();
    testLinkChanges();
    testAccessCode();
    testAppletChangeIsFollowed();
    testCloseWaits();
    if (failures == 0) {
        std::printf("power_genius_setup_test: all checks passed\n");
    }
    return failures == 0 ? 0 : 1;
}
