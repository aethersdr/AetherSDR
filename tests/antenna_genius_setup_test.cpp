// The Antenna Genius setup window against an in-memory device that answers
// through the model's command writer. No socket is involved.
#include "TestSettingsProfile.h"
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
    CHECK(antennas->rowCount() == 8 && antennas->columnCount() == 17);
    CHECK(!apply->isEnabled());
    CHECK(dialog->findChild<QLabel*>("agSetupNotice")->isVisible());

    // Only the fields that changed are written; other antennas are untouched.
    antennas->item(3, 1 + 5)->setCheckState(Qt::Checked);
    antennas->item(3, 0)->setText("Hex beam");
    dialog->findChild<QComboBox*>("agSetupPermission")->setCurrentIndex(1);
    CHECK(antennas->item(3, 1)->checkState() == Qt::Checked);
    antennas->item(3, 1 + 5)->setCheckState(Qt::Checked);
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
    testLostLinkAnswersRequests();
    if (failures == 0) {
        std::puts("antenna_genius_setup_test: all checks passed");
    }
    return failures == 0 ? 0 : 1;
}
