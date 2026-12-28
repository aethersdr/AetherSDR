// The Antenna Genius setup window against an in-memory device that answers
// through the model's command writer. No socket is involved.
#include "TestSettingsProfile.h"
#include "gui/CanonMessageBox.h"
#include "gui/AntennaGeniusSetupDialog.h"
#include "models/AntennaGeniusModel.h"

#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QCheckBox>
#include <QTabWidget>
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
    // Answer the next question with its confirm button, after `before`.
    void confirmNext(std::function<void()> before = {}) const
    {
        QTimer::singleShot(0, dialog.data(), [this, before]() {
            if (before) {
                before();
            }
            auto* box = dialog->findChild<CanonMessageBox*>();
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

QStringList bandHeaders(const QTableWidget& table)
{
    QStringList names;
    for (int column = 1; column < table.columnCount(); ++column) {
        names.append(table.horizontalHeaderItem(column)->text());
    }
    return names;
}

void testBandColumns()
{
    Fixture f;
    f.device.add("band 2 name=80m freq_start=3.300000 freq_stop=4.000000");
    f.device.add("band 3 name=40m freq_start=6.800000 freq_stop=7.400000");
    f.device.add("band 11 name=60m freq_start=5.000000 freq_stop=6.000000");
    f.device.add("band 12 name=Custom_1 freq_start=0.000000 freq_stop=0.000000");
    f.device.add("antenna 1 name=Antenna_1 tx=1000 rx=0001 inband=0000 hotkey=0"); // allowed on band 12
    f.open();
    auto* antennas = f.find<QTableWidget>("agSetupAntennas");
    auto* bands = f.find<QTableWidget>("agSetupBands");
    CHECK(bandHeaders(*antennas) == QStringList({"None", "80m", "60m", "40m", "20m"}));

    // A check box changes the band its column shows. The hidden band's
    // permission is kept.
    antennas->item(0, 3)->setCheckState(Qt::Checked);
    f.apply();
    CHECK(settle(*f.dialog));
    CHECK(f.device.writes == QStringList({"antenna set 1 tx=1800"}));

    // Defining a band shows it; the table follows the Bands page at once.
    const int custom = bands->rowCount() - 1;
    bands->item(custom, 0)->setText("630m");
    bands->item(custom, 1)->setText("0.472");
    CHECK(!bandHeaders(*antennas).contains("630m"));
    bands->item(custom, 2)->setText("0.479");
    CHECK(bandHeaders(*antennas) == QStringList({"None", "630m", "80m", "60m", "40m", "20m"}));
    CHECK(antennas->item(0, 2)->checkState() == Qt::Checked);
    bands->item(custom, 2)->setText("0.4x"); // half typed
    CHECK(bandHeaders(*antennas).size() == 5);
    bands->item(custom, 2)->setText("0");
    CHECK(bandHeaders(*antennas) == QStringList({"None", "80m", "60m", "40m", "20m"}));

    // A standard band stays without a range: BCD selects it by number.
    CHECK(bands->item(0, 0)->text() == "80m" || bands->item(1, 0)->text() == "80m");
    const int row80 = bands->item(0, 0)->text() == "80m" ? 0 : 1;
    bands->item(row80, 1)->setText("0");
    bands->item(row80, 2)->setText("0");
    CHECK(bandHeaders(*antennas).contains("80m"));

    for (const char* text : {"nan", "inf"}) { // not a frequency to sort by
        bands->item(row80, 1)->setText(text);
        CHECK(bandHeaders(*antennas) == QStringList({"None", "80m", "60m", "40m", "20m"}));
    }

    // A band number with no bit in the masks is not shown, and is reported.
    f.device.add("band 16 name=High freq_start=1.000000 freq_stop=2.000000");
    f.device.add("band 40 name=Higher freq_start=1.000000 freq_stop=2.000000");
    f.find<QPushButton>("agSetupReload")->click();
    CHECK(settle(*f.dialog));
    CHECK(bandHeaders(*antennas) == QStringList({"None", "80m", "60m", "40m", "20m"}));
    CHECK(status(*f.dialog).contains("band list (unreadable reply)"));

    // Without the band list every slot is shown.
    f.device.failRead = QStringLiteral("band list");
    f.find<QPushButton>("agSetupReload")->click();
    CHECK(settle(*f.dialog));
    CHECK(antennas->columnCount() == 17);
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
    testBandColumns();
    testCloseDuringApply();
    testLostLinkAnswersRequests();
    if (failures == 0) {
        std::puts("antenna_genius_setup_test: all checks passed");
    }
    return failures == 0 ? 0 : 1;
}
