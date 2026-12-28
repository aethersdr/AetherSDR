// The Antenna Genius setup window against an in-memory device that answers
// through the model's command writer. No socket is involved.
#include "TestSettingsProfile.h"
#include "gui/CanonMessageBox.h"
#include "gui/AntennaGeniusSetupDialog.h"
#include "models/AntennaGeniusModel.h"

#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QCheckBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTableWidget>
#include <QTest>
#include <QTimer>

#include <cstdio>

namespace AetherSDR {
struct AntennaGeniusModelTestAccess {
    static void attach(AntennaGeniusModel& model, std::function<void(const QByteArray&)> writer)
    {
        model.m_commandWriter = std::move(writer);
        model.m_connected = true;
        model.m_device.name = QStringLiteral("Antenna Genius");
        model.m_device.radioPorts = 2;
    }
    static void line(AntennaGeniusModel& model, const QString& text) { model.processLine(text); }
    static void transmitting(AntennaGeniusModel& model, bool on) { model.m_portA.transmitting = on; }
    static void drop(AntennaGeniusModel& model)
    {
        model.m_connected = false;
        emit model.disconnected();
    }
    static void reconnect(AntennaGeniusModel& model)
    {
        model.m_connected = true;
        emit model.connected();
    }
    static void guessPorts(AntennaGeniusModel& model, int ports) { model.m_device.radioPorts = ports; }
};
}

using namespace AetherSDR;

namespace {
int failures = 0;
#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    ++failures; } } while (false)

struct FakeDevice {
    AntennaGeniusModel& model;
    AntennaGeniusSetupDialog::Records records;
    QStringList writes;
    int refuseWith{0};
    bool ignoreWrites{false};
    QString rawStatus;                              // sent instead of a write's status
    QString failRead;                               // this read is refused
    std::function<void(const QString&)> onWrite;    // runs before a write is answered
    QStringList reads;

    explicit FakeDevice(AntennaGeniusModel& m) : model(m)
    {
        for (int i = 1; i <= 8; ++i) {
            add(QStringLiteral("antenna %1 name=Antenna_%1 tx=0000 rx=0001 inband=0000 hotkey=0").arg(i));
        }
        add(QStringLiteral("band 0 name=None freq_start=0.000000 freq_stop=0.000000"));
        add(QStringLiteral("band 5 name=20m freq_start=13.800000 freq_stop=14.550000"));
        for (int i = 1; i <= 2; ++i) {
            add(QStringLiteral("port %1 auto=1 source=AUTO band=0 rxant=4 txant=0 inband=0 tx=0 inhibit=0").arg(i));
            add(QStringLiteral("flex %1 serial= ant=ANT%1 ptt=LAN").arg(i));
        }
        add(QStringLiteral("conf name=Antenna_Genius inband_port=0 bandcheck=1"));
        add(QStringLiteral("network dhcp=1 address=192.0.2.3 netmask=255.255.255.0 gateway=192.0.2.1 auth=0"));
        add(QStringLiteral("stack in_use=0 serial= mode=0"));
        add(QStringLiteral("info v=4.1.19 hw=4.0 serial=00-00-01 ports=2 antennas=8 mode=master config=readonly"));
        AntennaGeniusModelTestAccess::attach(model, [this](const QByteArray& bytes) {
            const QString text = QString::fromUtf8(bytes).trimmed();
            QTimer::singleShot(0, &model, [this, text]() { answer(text); });
        });
    }
    void add(const QString& line)
    {
        const auto [key, fields] = AntennaGeniusSetupDialog::parseRecord(line);
        records.insert(key, fields);
    }
    void reply(const QString& seq, int code, const QString& body)
    {
        AntennaGeniusModelTestAccess::line(model, QStringLiteral("R%1|%2|%3").arg(seq)
                                                      .arg(code, 0, 16).arg(body));
    }
    static QString text(const QString& key, const AntennaGeniusSetupDialog::Fields& fields)
    {
        QString line = key;
        for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
            line += QStringLiteral(" %1=%2").arg(it.key(), it.value());
        }
        return line;
    }
    void answer(const QString& line)
    {
        const QString seq = line.section('|', 0, 0).mid(1);
        const QString command = line.section('|', 1);
        const QStringList words = command.split(' ');
        const QString verb = words.value(1);
        if (verb == "list" || verb == "get") {
            reads.append(command);
            if (command == failRead) {
                reply(seq, 0x10, {});
                return;
            }
        }
        if (verb == "list") {
            if (words[0] == "flex") {
                reply(seq, 0, "flex model=FLEX-8600 serial=1111-2222 nickname=Shack callsign=N0CALL");
            } else if (words[0] != "stack") {
                for (auto it = records.cbegin(); it != records.cend(); ++it) {
                    if (it.key().startsWith(words[0] + ' ')) {
                        reply(seq, 0, text(it.key(), it.value()));
                    }
                }
            }
            reply(seq, 0, {});
        } else if (verb == "get") {
            const QString key = words.size() > 2 ? words[0] + ' ' + words[2] : words[0];
            reply(seq, 0, text(key, records.value(key)));
        } else {
            writes.append(command);
            if (onWrite) {
                onWrite(command);
            }
            if (!rawStatus.isEmpty()) {
                AntennaGeniusModelTestAccess::line(model, QStringLiteral("R%1|%2|").arg(seq, rawStatus));
                return;
            }
            if (refuseWith != 0) {
                reply(seq, refuseWith, {});
                return;
            }
            if (!ignoreWrites && verb == "set") {
                bool numeric = false;
                words.value(2).toInt(&numeric);
                const QString key = numeric ? words[0] + ' ' + words[2] : words[0];
                const auto fields = AntennaGeniusSetupDialog::parseRecord(command).second;
                for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
                    records[key][it.key()] = it.value();
                }
            }
            reply(seq, 0, {});
        }
    }
};

QString status(const QWidget& dialog)
{
    return dialog.findChild<QLabel*>("agSetupStatus")->text();
}

bool settle(const QWidget& dialog)
{
    return QTest::qWaitFor([&]() {
        return dialog.findChild<QPushButton*>("agSetupReload")->isEnabled();
    }, 3000);
}

void testPure()
{
    using Dialog = AntennaGeniusSetupDialog;
    const auto flex = Dialog::parseRecord("flex 1 serial= ant=ANT1 ptt=LAN");
    CHECK(flex.first == "flex 1");
    CHECK(flex.second.contains("serial") && flex.second.value("serial").isEmpty());
    CHECK(flex.second.value("ant") == "ANT1");
    CHECK(Dialog::parseRecord("conf name=X").first == "conf");
    CHECK(Dialog::setCommand("antenna 1", {{"tx", "0020"}, {"name", "A"}},
                             {{"tx", "20"}, {"name", "A"}}).isEmpty());
    CHECK(Dialog::setCommand("antenna 1", {{"tx", "0000"}, {"name", "A"}},
                             {{"tx", "0020"}, {"name", "A"}}) == "antenna set 1 tx=0020");
    CHECK(Dialog::setCommand("flex 1", flex.second,
                             {{"serial", "1-2"}, {"ant", "ANT1"}, {"ptt", "LAN"}})
          == "flex set 1 ant=ANT1 ptt=LAN serial=1-2");
    CHECK(Dialog::setCommand("output 1", {{"state", "010000000000"}}, {{"state", "10000000000"}}).isEmpty());
    CHECK(Dialog::deviceName("  My  beam|x=1\r\n") == "My_beamx1");
    // Accents survive, in one spelling; separators and controls do not.
    CHECK(Dialog::deviceName(QStringLiteral("D\u00edpolo e\u0301\u2028\u0007x"))
          == QStringLiteral("D\u00edpolo_\u00e9_x"));
    // The device refuses auto=1 alone, and a detected source or band matching
    // the wanted one still has to be stored.
    CHECK(Dialog::setCommand("port 2", {{"auto", "0"}, {"source", "MANUAL"}, {"band", "5"}},
                             {{"auto", "1"}}) == "port set 2 auto=1 source=AUTO");
    CHECK(Dialog::setCommand("port 1", {{"auto", "1"}, {"source", "FLEX"}, {"band", "5"}},
                             {{"auto", "0"}, {"source", "FLEX"}}) == "port set 1 auto=0 source=FLEX");
    CHECK(Dialog::setCommand("port 1", {{"auto", "1"}, {"source", "FLEX"}, {"band", "5"}},
                             {{"auto", "0"}, {"source", "MANUAL"}, {"band", "5"}})
          == "port set 1 auto=0 band=5 source=MANUAL");
    CHECK(Dialog::setCommand("port 1", {{"auto", "1"}, {"source", "FLEX"}}, {{"auto", "1"}}).isEmpty());
    const Dialog::Fields lease{{"dhcp", "1"}, {"address", "192.0.2.3"}, {"netmask", "255.255.255.0"},
                               {"gateway", "192.0.2.1"}, {"auth", "a=b"}};
    Dialog::Fields fixed = lease;
    fixed["dhcp"] = "0";
    CHECK(Dialog::setCommand("network", lease, fixed)
          == "network set address=192.0.2.3 dhcp=0 gateway=192.0.2.1 netmask=255.255.255.0");
    CHECK(Dialog::setCommand("output 1", {{"hotkey", "0A1F"}}, {{"hotkey", "a1f"}}).isEmpty());
}

// Answer the next question with its confirm button, after `before`.
void confirmNext(QWidget& dialog, const std::function<void()>& before = {})
{
    QTimer::singleShot(0, &dialog, [&dialog, before]() {
        if (before) {
            before();
        }
        auto* box = dialog.findChild<CanonMessageBox*>();
        CHECK(box);
        if (!box) return;
        for (auto* button : box->findChildren<QPushButton*>()) {
            if (!button->text().isEmpty() && button->text() != "Cancel") {
                button->click();
                return;
            }
        }
        CHECK(false);
        box->reject();
    });
}

// A window on a fresh device, read once.
struct Fixture {
    AntennaGeniusModel model;
    FakeDevice device{model};
    QPointer<AntennaGeniusSetupDialog> dialog;

    void open()
    {
        dialog = new AntennaGeniusSetupDialog(&model);
        dialog->show();
        CHECK(settle(*dialog));
        device.reads.clear();
    }
    ~Fixture() { delete dialog; }
    template <typename W> W* find(const char* name) const { return dialog->findChild<W*>(name); }
    void rename(int row, const QString& name) const
    {
        find<QTableWidget>("agSetupAntennas")->item(row, 0)->setText(name);
    }
    void apply() const { find<QPushButton>("agSetupApply")->click(); }
    void confirmNext(const std::function<void()>& before = {}) const
    {
        ::confirmNext(*dialog, before);
    }
    int count(const QString& read) const { return static_cast<int>(device.reads.count(read)); }
};

void testTransmitDuringApply()
{
    Fixture f;
    f.open();
    f.rename(0, "One");
    f.rename(1, "Two");
    f.device.onWrite = [&f](const QString&) { AntennaGeniusModelTestAccess::transmitting(f.model, true); };
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes == QStringList({"antenna set 1 name=One"}));
    CHECK(status(*f.dialog).contains("started transmitting"));
    // What was sent is read back; what was not is the device's own again.
    CHECK(f.find<QTableWidget>("agSetupAntennas")->item(0, 0)->text() == "One");
    CHECK(f.find<QTableWidget>("agSetupAntennas")->item(1, 0)->text() == "Antenna 2");
}

void testReconnectDuringQuestion()
{
    Fixture f;
    f.open();
    const auto swapDevice = [&f]() {
        AntennaGeniusModelTestAccess::drop(f.model);
        AntennaGeniusModelTestAccess::reconnect(f.model);
        CHECK(settle(*f.dialog));
    };
    f.find<QCheckBox>("agSetupDhcp")->setChecked(false);
    f.confirmNext(swapDevice);
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes.isEmpty() && status(*f.dialog).contains("Nothing was sent"));
    f.confirmNext(swapDevice);
    f.find<QPushButton>("agSetupFactoryReset")->click();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes.isEmpty() && status(*f.dialog).contains("Nothing was sent"));
}

void testNetworkGoesLast()
{
    Fixture f;
    f.open();
    // A setting that did not stick is named, and holds the network change back.
    f.device.ignoreWrites = true;
    f.find<QLineEdit>("agSetupName")->setText("Shack AG");
    f.find<QCheckBox>("agSetupDhcp")->setChecked(false);
    f.confirmNext();
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes == QStringList({"conf set name=Shack_AG"}));
    CHECK(status(*f.dialog).contains("did not keep: conf name")
          && status(*f.dialog).contains("network change was not sent"));

    // Otherwise it follows the read-back, and the restarting device is left
    // alone. A refused read of something else does not hold it back.
    f.device.ignoreWrites = false;
    f.device.failRead = QStringLiteral("output list");
    f.device.writes.clear();
    f.device.reads.clear();
    f.find<QLineEdit>("agSetupName")->setText("Shack AG");
    f.find<QCheckBox>("agSetupDhcp")->setChecked(false);
    f.confirmNext();
    f.apply();
    CHECK(QTest::qWaitFor([&]() { return status(*f.dialog).contains("Network change sent"); }, 3000));
    QTest::qWait(20);
    CHECK(f.device.writes == QStringList({"conf set name=Shack_AG",
        "network set address=192.0.2.3 dhcp=0 gateway=192.0.2.1 netmask=255.255.255.0"}));
    CHECK(f.count("conf get") == 1);
    f.device.failRead.clear();
    AntennaGeniusModelTestAccess::drop(f.model);
    CHECK(status(*f.dialog).contains("restart"));
    AntennaGeniusModelTestAccess::reconnect(f.model);
    CHECK(settle(*f.dialog));
    CHECK(!f.find<QCheckBox>("agSetupDhcp")->isChecked());

    // A code on its own restarts nothing, so it is checked.
    f.device.writes.clear();
    f.find<QLineEdit>("agSetupAuthCode")->setText("1234");
    f.confirmNext();
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes == QStringList({"network set auth=1234"}));
    CHECK(status(*f.dialog).contains("read back") && status(*f.dialog).contains("Peripherals"));

    // Reboot does not read from a device that is going away either.
    f.device.reads.clear();
    f.confirmNext();
    f.find<QPushButton>("agSetupReboot")->click();
    CHECK(settle(*f.dialog));
    QTest::qWait(20);
    CHECK(f.device.reads.isEmpty() && status(*f.dialog).contains("restarting"));
}

void testRepliesThatCannotBeTrusted()
{
    for (const char* bad : {"zz", "", "1FFFFFFFF", "-0"}) {
        Fixture f;
        f.open();
        f.rename(0, "One");
        f.rename(1, "Two");
        f.device.rawStatus = QString::fromLatin1(bad);
        if (f.device.rawStatus.isEmpty()) {
            f.device.rawStatus = QStringLiteral(" ");
        }
        f.apply();
        CHECK(settle(*f.dialog));
        CHECK(f.device.writes.size() == 1 && status(*f.dialog).contains("unreadable reply"));
    }
    // A record that could not be read is not reported as "not kept".
    Fixture f;
    f.open();
    f.rename(0, "One");
    f.device.failRead = QStringLiteral("antenna list");
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(status(*f.dialog).contains("Could not read: antenna list")
          && !status(*f.dialog).contains("did not keep"));
}

void testWhatTheDeviceReports()
{
    Fixture f;
    // Connected by address, the model has only guessed one port.
    AntennaGeniusModelTestAccess::guessPorts(f.model, 1);
    f.device.records["conf"].remove("bandcheck");
    f.device.records["port 1"] = {{"auto", "0"}, {"source", "AUTO"}, {"band", "0"}};
    f.device.records["network"]["auth"] = "ab=12";
    f.device.add("group 1 in_use=1 name=G mode=ANT antenna=1 allow_none=1");
    f.device.add("output 1 in_use=1 group=1 name=O state=01 hotkey=0A1F trx=0");
    f.open();
    CHECK(f.find<QComboBox>("agSetupPort2Source")->isVisibleTo(f.dialog->findChild<QTabWidget*>()->widget(2)));
    // None of this counts as a change or an error.
    CHECK(!f.find<QPushButton>("agSetupApply")->isEnabled());
    CHECK(status(*f.dialog) == "Settings read from the device.");
    // Older firmware: band protection is dimmed and says why.
    auto* protection = f.find<QCheckBox>("agSetupBandProtection");
    CHECK(!protection->isHidden() && !protection->isEnabled());
    CHECK(protection->accessibleDescription().contains("4.1.7") && protection->toolTip().contains("4.1.7"));
    f.rename(0, QStringLiteral("D\u00edpolo"));
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes == QStringList({QStringLiteral("antenna set 1 name=D\u00edpolo")}));
    CHECK(status(*f.dialog) == "Settings applied and read back.");
    f.device.writes.clear();
    auto* source = f.find<QComboBox>("agSetupPort1Source");
    source->setCurrentIndex(source->findData("AUTO"));
    f.find<QTableWidget>("agSetupOutputs")->item(0, 4)->setText("0C2F");
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes == QStringList({
        "output set 1 group=1 hotkey=0C2F in_use=1 name=O state=01 trx=0",
        "port set 1 auto=1 source=AUTO"}));
}

void testBandNumbers()
{
    // A band number is a bit position in the antennas' masks. One without a bit
    // is not shown, and is reported.
    Fixture f;
    f.device.add("band 16 name=High freq_start=1.000000 freq_stop=2.000000");
    f.device.add("band 40 name=Higher freq_start=1.000000 freq_stop=2.000000");
    f.open();
    CHECK(f.find<QTableWidget>("agSetupAntennas")->columnCount() == 3); // name, None, 20m
    CHECK(status(*f.dialog).contains("band list (unreadable reply)"));
}

void testCloseDuringApply()
{
    for (const bool refuse : {false, true}) {
        Fixture f;
        f.open();
        for (int row = 0; row < 3; ++row) {
            f.rename(row, QStringLiteral("New %1").arg(row));
        }
        f.device.onWrite = [&f, refuse](const QString&) {
            if (f.device.writes.size() == 1) {
                f.dialog->close();
                CHECK(f.dialog->isVisible() && status(*f.dialog).contains("closes when it is done"));
            } else if (refuse) {
                f.device.refuseWith = 0x20;
            }
        };
        f.apply();
        if (refuse) {
            CHECK(settle(*f.dialog));
            CHECK(f.device.writes.size() == 2 && f.dialog->isVisible());
            CHECK(status(*f.dialog).contains("refused"));
            f.dialog->close(); // now nothing is being written
        }
        CHECK(QTest::qWaitFor([&]() { return f.dialog.isNull(); }, 3000));
        CHECK(refuse || (f.device.writes.size() == 3 && f.count("antenna list") >= 1));
    }
}

void testWindow()
{
    AntennaGeniusModel model;
    FakeDevice device(model);
    auto* dialog = new AntennaGeniusSetupDialog(&model);
    QPointer<AntennaGeniusSetupDialog> alive(dialog);
    dialog->show();
    CHECK(settle(*dialog));
    CHECK(!dialog->isModal());
    CHECK(device.writes.isEmpty());

    auto* apply = dialog->findChild<QPushButton*>("agSetupApply");
    auto* antennas = dialog->findChild<QTableWidget*>("agSetupAntennas");
    CHECK(antennas->rowCount() == 8 && antennas->columnCount() == 3);
    CHECK(!apply->isEnabled());
    CHECK(dialog->findChild<QLabel*>("agSetupNotice")->isVisible());

    // Only the fields that changed are written; other antennas are untouched.
    antennas->item(3, 2)->setCheckState(Qt::Checked);
    antennas->item(3, 0)->setText("Hex beam");
    dialog->findChild<QComboBox*>("agSetupPermission")->setCurrentIndex(1);
    CHECK(antennas->item(3, 1)->checkState() == Qt::Checked);
    antennas->item(3, 2)->setCheckState(Qt::Checked);
    auto* radio = dialog->findChild<QComboBox*>("agSetupPort1Radio");
    radio->setCurrentIndex(radio->findData("1111-2222"));
    CHECK(apply->isEnabled());
    apply->click();
    CHECK(settle(*dialog));
    CHECK(device.writes == QStringList({"antenna set 4 name=Hex_beam rx=0021 tx=0020",
                                        "flex set 1 ant=ANT1 ptt=LAN serial=1111-2222"}));
    CHECK(status(*dialog) == "Settings applied and read back.");
    CHECK(!apply->isEnabled());

    // Band protection is one field on the Advanced page, sent by itself.
    device.writes.clear();
    auto* tabs = dialog->findChild<QTabWidget*>();
    auto* protection = dialog->findChild<QCheckBox*>("agSetupBandProtection");
    CHECK(tabs && tabs->tabText(tabs->count() - 1) == "Advanced"
          && tabs->widget(tabs->count() - 1)->isAncestorOf(protection));
    CHECK(protection->isChecked());
    protection->setChecked(false);
    apply->click();
    CHECK(settle(*dialog));
    CHECK(device.writes == QStringList({"conf set bandcheck=0"}));
    CHECK(!protection->isChecked() && !apply->isEnabled());

    // A new group and output are sent whole.
    device.writes.clear();
    dialog->findChild<QPushButton*>("agSetupAddGroup")->click();
    dialog->findChild<QPushButton*>("agSetupAddOutput")->click();
    apply->click();
    CHECK(settle(*dialog));
    CHECK(device.writes == QStringList({
        "group set 1 allow_none=1 antenna=1 in_use=1 mode=ANT name=Group_1",
        "output set 1 group=1 hotkey=0 in_use=1 name=Output_1 state=00 trx=0"}));

    // An accepted write that did not stick is reported.
    device.writes.clear();
    device.ignoreWrites = true;
    dialog->findChild<QLineEdit*>("agSetupName")->setText("Shack AG");
    apply->click();
    CHECK(settle(*dialog));
    CHECK(status(*dialog).contains("did not keep") && status(*dialog).contains("conf name"));
    device.ignoreWrites = false;

    // A refusal stops the remaining writes and is named.
    device.writes.clear();
    device.refuseWith = 0x20;
    antennas->item(0, 0)->setText("One");
    antennas->item(1, 0)->setText("Two");
    apply->click();
    CHECK(settle(*dialog));
    CHECK(device.writes.size() == 1);
    CHECK(status(*dialog).contains("refused") && status(*dialog).contains("invalid value"));
    CHECK(antennas->item(0, 0)->text() == "Antenna 1");
    device.refuseWith = 0;

    // Nothing is written while a port transmits, or with an invalid band edge.
    device.writes.clear();
    antennas->item(0, 0)->setText("One");
    AntennaGeniusModelTestAccess::transmitting(model, true);
    apply->click();
    CHECK(device.writes.isEmpty() && status(*dialog).contains("transmitting"));
    AntennaGeniusModelTestAccess::transmitting(model, false);
    dialog->findChild<QTableWidget*>("agSetupBands")->item(0, 1)->setText("abc");
    CHECK(!apply->isEnabled());

    AntennaGeniusModelTestAccess::drop(model);
    CHECK(!apply->isEnabled() && status(*dialog).contains("disconnected"));
    dialog->close();
    CHECK(QTest::qWaitFor([&]() { return alive.isNull(); }, 1000));
}

// Click a button that opens the file chooser, and pick a path in it.
void chooseFile(QWidget& dialog, const char* button, const QString& path,
                const std::function<void()>& whileOpen = {})
{
    bool chosen = false;
    QTimer::singleShot(0, &dialog, [&]() {
        auto* chooser = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        CHECK(chooser);
        if (!chooser) {
            return;
        }
        if (whileOpen) {
            whileOpen();
        }
        chosen = true;
        if (path.isEmpty()) {
            chooser->reject();
            return;
        }
        chooser->findChild<QLineEdit*>()->setText(path);
        static_cast<QDialog*>(chooser)->accept();
        if (chooser->isVisible()) {
            CHECK(!"the chooser refused the path");
            chooser->reject();
        }
    });
    dialog.findChild<QPushButton*>(button)->click();
    CHECK(chosen);
}

void writeFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    CHECK(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
}

void testSettingsFile()
{
    QTemporaryDir directory;
    AntennaGeniusModel model;
    FakeDevice device(model);
    device.add("group 1 in_use=1 name=Old mode=ANT antenna=1 allow_none=1");
    device.add("group 2 in_use=1 name=Gone mode=BAND bands=0002 allow_none=1");
    device.add("output 1 in_use=1 group=1 name=Amp mask=00 state=01 hotkey=6007B trx=0");
    device.add("output 2 in_use=1 group=2 name=Fan mask=00 state=02 hotkey=0 trx=0");
    device.records["network"]["auth"] = "SECRET99";
    AntennaGeniusSetupDialog dialog(&model);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    dialog.show();
    CHECK(settle(dialog));
    auto* apply = dialog.findChild<QPushButton*>("agSetupApply");
    auto* antennas = dialog.findChild<QTableWidget*>("agSetupAntennas");
    auto* outputs = dialog.findChild<QTableWidget*>("agSetupOutputs");
    for (const char* name : {"agSetupImport", "agSetupExport"}) {
        CHECK(!dialog.findChild<QPushButton*>(name)->accessibleName().isEmpty());
    }
    // A hotkey with hex letters is valid.
    outputs->item(0, 1)->setText("Amp 1");
    CHECK(apply->isEnabled());
    outputs->item(0, 1)->setText("Amp");

    // Export writes what the device holds, not the edit, and no secret.
    antennas->item(0, 0)->setText("Unapplied");
    const QString exported = directory.filePath("out.json");
    chooseFile(dialog, "agSetupExport", exported);
    QFile file(exported);
    CHECK(file.open(QIODevice::ReadOnly));
    const QByteArray original = file.readAll();
    file.close();
    CHECK(original.contains("Antenna 1") && !original.contains("Unapplied"));
    CHECK(!original.contains("SECRET99") && !original.contains("192.0.2"));
    CHECK(status(dialog).contains("Exported") && status(dialog).contains("not applied"));
    CHECK(antennas->item(0, 0)->text() == "Unapplied" && device.writes.isEmpty());

    // Importing it back replaces the edit and leaves nothing to apply.
    chooseFile(dialog, "agSetupImport", exported);
    CHECK(antennas->item(0, 0)->text() == "Antenna 1" && !apply->isEnabled());
    CHECK(status(dialog).contains("matches the device"));

    // A bad file, or Cancel, changes nothing.
    const QString path = directory.filePath("in.json");
    antennas->item(1, 0)->setText("Mine");
    QByteArray bad = original;
    writeFile(path, bad.replace("Antenna 1", "a\\r\\nC1|reboot"));
    chooseFile(dialog, "agSetupImport", path);
    CHECK(status(dialog).contains("Nothing imported") && antennas->item(0, 0)->text() == "Antenna 1");
    chooseFile(dialog, "agSetupImport", {});
    CHECK(antennas->item(1, 0)->text() == "Mine" && device.writes.isEmpty());

    // Import shows edits; only Apply sends, and only what differs.
    writeFile(path,
        "{\"Antennas\":[{\"Index\":4,\"Name\":\"Hex beam\",\"TX\":32,\"RX\":33,\"Inband\":0,\"Hotkey\":7}],"
        "\"Bands\":[{\"Index\":5,\"Name\":\"20m\",\"FreqStart\":14.0,\"FreqStop\":14.55}],"
        "\"OutputGroups\":[{\"Index\":1,\"Name\":\"New\",\"Mode\":0,\"Antenna\":0,\"AntennaItem\":null,"
        "\"Bands\":32,\"AllowNone\":false,\"Outputs\":["
        "{\"Index\":1,\"Name\":\"Amp\",\"Mask\":[0,0,0,0],\"State\":[0,32768,0,0],\"ToggleRX\":true},"
        "{\"Index\":3,\"Name\":\"Add\",\"Mask\":[0,0,0,0],\"State\":[4,0,0,0],\"ToggleRX\":false}]}]}");
    antennas->item(1, 0)->setText("Antenna 2");
    chooseFile(dialog, "agSetupImport", path);
    CHECK(device.writes.isEmpty() && apply->isEnabled());
    CHECK(status(dialog).contains("groups: 1, outputs: 1"));
    confirmNext(dialog);
    apply->click();
    CHECK(settle(dialog));
    CHECK(device.writes == QStringList({
        "antenna set 4 name=Hex_beam rx=0021 tx=0020",
        "band set 5 freq_start=14.000000",
        "group set 1 allow_none=0 bands=0020 in_use=1 mode=BAND name=New",
        "output set 1 group=1 hotkey=6007B in_use=1 name=Amp state=800000000000 trx=1",
        "output set 2 group=2 hotkey=0 in_use=0 name=Fan state=02 trx=0",
        "output set 3 group=1 hotkey=0 in_use=1 name=Add state=04 trx=0",
        "group set 2 allow_none=1 bands=0002 in_use=0 mode=BAND name=Gone"}));
    CHECK(status(dialog) == "Settings applied and read back.");

    // The link can drop while the chooser is open.
    device.writes.clear();
    chooseFile(dialog, "agSetupImport", exported, [&]() { AntennaGeniusModelTestAccess::drop(model); });
    CHECK(device.writes.isEmpty() && !apply->isEnabled());
    CHECK(antennas->item(3, 0)->text() == "Hex beam");

    // Or come back, perhaps to another device; the file was meant for the first.
    const auto reconnect = [&]() {
        AntennaGeniusModelTestAccess::drop(model);
        AntennaGeniusModelTestAccess::reconnect(model);
        CHECK(settle(dialog));
    };
    reconnect();
    chooseFile(dialog, "agSetupImport", exported, reconnect);
    CHECK(antennas->item(3, 0)->text() == "Hex beam" && !apply->isEnabled());
    CHECK(status(dialog).contains("connection changed"));
    const QString refused = directory.filePath("refused.json");
    chooseFile(dialog, "agSetupExport", refused, reconnect);
    CHECK(!QFile::exists(refused) && status(dialog).contains("connection changed"));

    // A list that was not read is neither exported nor taken as empty.
    device.failRead = "group list";
    dialog.findChild<QPushButton*>("agSetupReload")->click();
    CHECK(settle(dialog));
    dialog.findChild<QPushButton*>("agSetupExport")->click();
    CHECK(status(dialog).contains("Could not read group list"));
}

const char* const kOneOutput =
    "{\"OutputGroups\":[{\"Index\":1,\"Name\":\"Old\",\"Mode\":1,\"Antenna\":1,\"AntennaItem\":null,"
    "\"Bands\":0,\"AllowNone\":true,\"Outputs\":[{\"Index\":1,\"Name\":\"Renamed\","
    "\"Mask\":[0,0,0,0],\"State\":[1,0,0,0],\"ToggleRX\":false}]}]}";

void addOutputs(FakeDevice& device)
{
    device.add("group 1 in_use=1 name=Old mode=ANT antenna=1 allow_none=1");
    device.add("group 2 in_use=1 name=Gone mode=BAND bands=0002 allow_none=1");
    device.add("output 1 in_use=1 group=1 name=Amp mask=00 state=01 hotkey=6007B trx=0");
    device.add("output 2 in_use=1 group=2 name=Fan mask=00 state=02 hotkey=0 trx=0");
}

void testRefusedImportKeepsTheDraft()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("in.json");
    Fixture f;
    f.open();
    f.rename(0, "Mine");
    writeFile(path, "{\"Antennas\":["
                    "{\"Index\":1,\"Name\":\"   \",\"TX\":0,\"RX\":1,\"Inband\":0,\"Hotkey\":0},"
                    "{\"Index\":2,\"Name\":\"Other\",\"TX\":0,\"RX\":1,\"Inband\":0,\"Hotkey\":0}]}");
    chooseFile(*f.dialog, "agSetupImport", path);
    auto* antennas = f.find<QTableWidget>("agSetupAntennas");
    CHECK(status(*f.dialog).contains("Nothing imported") && status(*f.dialog).contains("antenna 1"));
    CHECK(antennas->item(0, 0)->text() == "Mine" && antennas->item(1, 0)->text() == "Antenna 2");
    CHECK(f.device.writes.isEmpty());
}

void testImportKeepsAnEditedHotkey()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("in.json");
    writeFile(path, kOneOutput);
    Fixture f;
    addOutputs(f.device);
    f.open();
    auto* outputs = f.find<QTableWidget>("agSetupOutputs");
    outputs->item(0, 4)->setText("6007C");
    chooseFile(*f.dialog, "agSetupImport", path);
    CHECK(outputs->item(0, 1)->text() == "Renamed" && outputs->item(0, 4)->text() == "6007C");
}

void testRemovalIsShownAndConfirmed()
{
    QTemporaryDir directory;
    const QString path = directory.filePath("in.json");
    writeFile(path, kOneOutput);
    const QString removal = QStringLiteral("remove output groups: 1, outputs: 1");
    Fixture f;
    addOutputs(f.device);
    f.open();

    // Still shown after another edit, and after an error is corrected.
    f.find<QCheckBox>("agSetupDhcp")->setChecked(false);
    f.find<QLineEdit>("agSetupAddress")->setText("bad");
    chooseFile(*f.dialog, "agSetupImport", path);
    CHECK(status(*f.dialog).contains("IPv4"));
    f.find<QCheckBox>("agSetupDhcp")->setChecked(true);
    CHECK(status(*f.dialog).contains(removal));
    f.rename(0, "One");
    CHECK(status(*f.dialog).contains(removal));
    CHECK(f.find<QLabel>("agSetupStatus")->property("tone").toString() == "warning");

    // Cancel sends nothing and keeps the edits.
    bool asked = false;
    QTimer::singleShot(0, f.dialog.data(), [&]() {
        auto* box = f.dialog->findChild<CanonMessageBox*>();
        CHECK(box);
        if (box) {
            asked = true;
            box->reject();
        }
    });
    f.apply();
    QTest::qWait(20);
    CHECK(asked && f.device.writes.isEmpty());
    CHECK(f.find<QTableWidget>("agSetupAntennas")->item(0, 0)->text() == "One");

    f.confirmNext();
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes.size() == 4 && f.device.writes.filter("in_use=0").size() == 2);
    CHECK(status(*f.dialog) == "Settings applied and read back.");

    // Clearing "In use" by hand asks as well.
    f.device.writes.clear();
    f.find<QTableWidget>("agSetupOutputs")->item(0, 0)->setCheckState(Qt::Unchecked);
    CHECK(status(*f.dialog).contains("remove output groups: 0, outputs: 1"));
    f.confirmNext();
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes.size() == 1);
}

void testAutoModeNamesItsSource()
{
    AntennaGeniusModel model;
    QByteArray sent;
    AntennaGeniusModelTestAccess::attach(model, [&sent](const QByteArray& b) { sent = b; });
    model.setAutoMode(2, true);
    CHECK(sent.endsWith("|port set 2 auto=1 source=AUTO\r\n"));
}

void testLostLinkAnswersRequests()
{
    AntennaGeniusModel model;
    QStringList sent;
    AntennaGeniusModelTestAccess::attach(model, [&sent](const QByteArray& b) { sent.append(QString::fromUtf8(b)); });
    int calls = 0;
    int code = 0;
    const auto reply = [&](int c, const QStringList&) { ++calls; code = c; };
    model.requestConfig("conf get", false, &model, reply);
    AntennaGeniusModelTestAccess::drop(model);
    CHECK(calls == 1 && code == AntennaGeniusModel::kConfigNoReply);
    AntennaGeniusModelTestAccess::attach(model, [&sent](const QByteArray& b) { sent.append(QString::fromUtf8(b)); });
    sent.clear();
    model.requestConfig("conf set name=a\r\nC1|reboot", false, &model, reply);
    QTest::qWait(1);
    CHECK(sent.isEmpty() && calls == 2);
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("antenna-genius-setup"));
    QApplication app(argc, argv);
    testPure();
    testWindow();
    testTransmitDuringApply();
    testReconnectDuringQuestion();
    testNetworkGoesLast();
    testRepliesThatCannotBeTrusted();
    testWhatTheDeviceReports();
    testBandNumbers();
    testCloseDuringApply();
    testSettingsFile();
    testRefusedImportKeepsTheDraft();
    testImportKeepsAnEditedHotkey();
    testRemovalIsShownAndConfirmed();
    testAutoModeNamesItsSource();
    testLostLinkAnswersRequests();
    if (failures == 0) {
        std::puts("antenna_genius_setup_test: all checks passed");
    }
    return failures == 0 ? 0 : 1;
}
