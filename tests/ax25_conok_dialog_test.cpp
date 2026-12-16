#include "gui/Ax25HfPacketDecodeDialog.h"

#include "TestSettingsProfile.h"
#include "core/pms/PmsMailbox.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25DecodedFrame.h"
#include "core/tnc/Ax25Connection.h"
#include "core/tnc/TncTerminal.h"
#include "gui/TncTerminalWidget.h"
#include "models/RadioModel.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QLineEdit>
#include <QSignalSpy>
#include <QtTest>

namespace AetherSDR {

struct Ax25DialogTestAccess {
    static QString formatMonitor(Ax25HfPacketDecodeDialog& dlg, const Ax25DecodedFrame& f)
    {
        return dlg.formatMonitorLine(f);
    }

    static TncTerminal* terminal(Ax25HfPacketDecodeDialog& dlg) { return dlg.m_terminal; }
    static TncTerminalWidget* widget(Ax25HfPacketDecodeDialog& dlg) { return dlg.m_terminalWidget; }
    static PmsMailbox* pms(Ax25HfPacketDecodeDialog& dlg) { return dlg.m_pms; }
    static QCheckBox* decodeBox(Ax25HfPacketDecodeDialog& dlg) { return dlg.m_enableDecode; }
    static QLineEdit* pmsListenEdit(Ax25HfPacketDecodeDialog& dlg) { return dlg.m_pmsListenCall; }
    static QLineEdit* pmsAliasEdit(Ax25HfPacketDecodeDialog& dlg) { return dlg.m_pmsAliasCall; }

    static bool armTerminal(Ax25HfPacketDecodeDialog& dlg)
    {
        return dlg.setTxProgram(Ax25HfPacketDecodeDialog::TxProgram::Terminal, true);
    }

    static bool terminalTxProgramValid(const Ax25HfPacketDecodeDialog& dlg)
    {
        return dlg.m_txPrograms[static_cast<std::size_t>(Ax25HfPacketDecodeDialog::TxProgram::Terminal)]
            .root.valid();
    }

    static void submitLine(Ax25HfPacketDecodeDialog& dlg, const QString& line)
    {
        dlg.submitTerminalLine(line);
    }

    static void setPmsEnabled(Ax25HfPacketDecodeDialog& dlg, bool on)
    {
        dlg.setPmsEnabled(on, false);
    }

    static void applyPmsConfig(Ax25HfPacketDecodeDialog& dlg)
    {
        dlg.applyPmsConfigFromUi(false);
    }

    static void setRadioSerial(RadioModel& radio, const QString& serial)
    {
        radio.m_lastInfo.serial = serial;
    }

    static void emitConnectionState(RadioModel& radio, bool connected)
    {
        emit radio.connectionStateChanged(connected);
    }

    static void emitInfoChanged(RadioModel& radio)
    {
        emit radio.infoChanged();
    }
};

} // namespace AetherSDR

using namespace AetherSDR;
using Access = Ax25DialogTestAccess;

namespace {

ax25::Address parseCall(const char* text)
{
    auto a = ax25::Address::parse(QString::fromLatin1(text));
    Q_ASSERT(a.has_value());
    return *a;
}

} // namespace

class Ax25ConokDialogTest : public QObject {
    Q_OBJECT

private slots:
    void radioDisconnectClearsStaleTerminalArm();
    void radioDisconnectResetsLiveOutboundSession();
    void monitorLineIsPlainText();
    void pmsListenAndAliasEditsWhileEnabledDisarmConok();
    void enablingPmsOnMatchingCallDisarmsConok();
    void radioDisconnectAndSwapDisarmConokAndClearTxProgram();
    void endToEndConversePasteEscapeDoesNotExecuteConok();
};

void Ax25ConokDialogTest::pmsListenAndAliasEditsWhileEnabledDisarmConok()
{
    RadioModel radio;
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    Ax25HfPacketDecodeDialog dlg(nullptr, &radio, nullptr);

    TncTerminal* term = Access::terminal(dlg);
    QVERIFY(term != nullptr);
    QVERIFY(Access::pms(dlg) != nullptr);

    // Enable PMS on KI6BCJ-10 (alias AETBBS), then arm CONOK on KI6BCJ-7.
    Access::pmsListenEdit(dlg)->setText(QStringLiteral("KI6BCJ-10"));
    Access::pmsAliasEdit(dlg)->setText(QStringLiteral("AETBBS"));
    Access::setPmsEnabled(dlg, true);
    QVERIFY(Access::pms(dlg)->isEnabled());

    Access::submitLine(dlg, QStringLiteral("MYCALL KI6BCJ-7"));
    Access::submitLine(dlg, QStringLiteral("CONOK ON"));
    QVERIFY(term->isConokEnabled());
    QVERIFY(Access::terminalTxProgramValid(dlg));

    // Editing PMS listen callsign to match Terminal MYCALL while PMS is already
    // enabled must disarm CONOK and clear the stored Terminal TX program.
    Access::pmsListenEdit(dlg)->setText(QStringLiteral("KI6BCJ-7"));
    Access::applyPmsConfig(dlg);
    QCoreApplication::processEvents();
    QVERIFY(!term->isConokEnabled());
    QVERIFY(!Access::terminalTxProgramValid(dlg));

    // Move PMS listen back to KI6BCJ-10, re-arm CONOK ON, then collide via PMS alias.
    Access::pmsListenEdit(dlg)->setText(QStringLiteral("KI6BCJ-10"));
    Access::applyPmsConfig(dlg);
    Access::submitLine(dlg, QStringLiteral("CONOK ON"));
    QVERIFY(term->isConokEnabled());
    QVERIFY(Access::terminalTxProgramValid(dlg));

    Access::pmsAliasEdit(dlg)->setText(QStringLiteral("KI6BCJ-7"));
    Access::applyPmsConfig(dlg);
    QCoreApplication::processEvents();
    QVERIFY(!term->isConokEnabled());
    QVERIFY(!Access::terminalTxProgramValid(dlg));
}

void Ax25ConokDialogTest::enablingPmsOnMatchingCallDisarmsConok()
{
    RadioModel radio;
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    Ax25HfPacketDecodeDialog dlg(nullptr, &radio, nullptr);

    TncTerminal* term = Access::terminal(dlg);
    Access::submitLine(dlg, QStringLiteral("MYCALL KI6BCJ-7"));
    Access::submitLine(dlg, QStringLiteral("CONOK ON"));
    QVERIFY(term->isConokEnabled());
    QVERIFY(Access::terminalTxProgramValid(dlg));

    Access::pmsListenEdit(dlg)->setText(QStringLiteral("KI6BCJ-7"));
    Access::setPmsEnabled(dlg, true);
    QCoreApplication::processEvents();
    QVERIFY(Access::pms(dlg)->isEnabled());
    QVERIFY(!term->isConokEnabled());
    QVERIFY(!Access::terminalTxProgramValid(dlg));
}

void Ax25ConokDialogTest::radioDisconnectAndSwapDisarmConokAndClearTxProgram()
{
    RadioModel radio;
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    Ax25HfPacketDecodeDialog dlg(nullptr, &radio, nullptr);

    TncTerminal* term = Access::terminal(dlg);
    QCheckBox* decodeBox = Access::decodeBox(dlg);
    QVERIFY(term != nullptr);
    QVERIFY(decodeBox != nullptr);

    int txCount = 0;
    QObject::connect(term, &TncTerminal::transmitFrame,
                     [&](const QByteArray&, const TxCoordinator::Request& req) {
        if (req.valid()) {
            ++txCount;
        }
    });

    // Connect radio A, arm CONOK ON, confirm modem checkbox is checked.
    Access::emitConnectionState(radio, true);
    Access::submitLine(dlg, QStringLiteral("MYCALL KI6BCJ-7"));
    Access::submitLine(dlg, QStringLiteral("CONOK ON"));
    QVERIFY(term->isConokEnabled());
    QVERIFY(Access::terminalTxProgramValid(dlg));
    QVERIFY(decodeBox->isChecked());

    // Radio disconnect while modem decode remains checked must disarm CONOK
    // and clear the stored Terminal TX program.
    Access::emitConnectionState(radio, false);
    QCoreApplication::processEvents();
    QVERIFY(decodeBox->isChecked());
    QVERIFY(!term->isConokEnabled());
    QVERIFY(!Access::terminalTxProgramValid(dlg));

    const QByteArray inboundSabm =
        ax25::Frame::makeU(parseCall("KI6BCJ-7"), parseCall("W7CALL-1"),
                           ax25::FrameType::SABM, true, true).encode();
    txCount = 0;
    term->onAirFrame(inboundSabm);
    QCOMPARE(txCount, 0);
    QVERIFY(!term->isConnected());

    // Reconnect radio A, re-arm CONOK ON, then simulate a radio swap to RAD-B
    // via infoChanged() (different serial) while decode stays checked.
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    Access::emitConnectionState(radio, true);
    Access::submitLine(dlg, QStringLiteral("CONOK ON"));
    QVERIFY(term->isConokEnabled());
    QVERIFY(Access::terminalTxProgramValid(dlg));

    Access::setRadioSerial(radio, QStringLiteral("RAD-B"));
    Access::emitInfoChanged(radio);
    QCoreApplication::processEvents();
    QVERIFY(!term->isConokEnabled());
    QVERIFY(!Access::terminalTxProgramValid(dlg));

    txCount = 0;
    term->onAirFrame(inboundSabm);
    QCOMPARE(txCount, 0);
    QVERIFY(!term->isConnected());

    // Re-arm CONOK ON and simulate direct radio swap via connectionStateChanged(true).
    Access::submitLine(dlg, QStringLiteral("CONOK ON"));
    QVERIFY(term->isConokEnabled());
    QVERIFY(Access::terminalTxProgramValid(dlg));

    Access::setRadioSerial(radio, QStringLiteral("RAD-C"));
    Access::emitConnectionState(radio, true);
    QCoreApplication::processEvents();
    QVERIFY(!term->isConokEnabled());
    QVERIFY(!Access::terminalTxProgramValid(dlg));
}

void Ax25ConokDialogTest::endToEndConversePasteEscapeDoesNotExecuteConok()
{
    RadioModel radio;
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    Ax25HfPacketDecodeDialog dlg(nullptr, &radio, nullptr);

    TncTerminal* term = Access::terminal(dlg);
    TncTerminalWidget* widget = Access::widget(dlg);
    QVERIFY(term != nullptr);
    QVERIFY(widget != nullptr);
    widget->resize(800, 480);

    // Bring up a real connected session in Converse mode.
    Ax25Connection peer;
    peer.setLocalAddress(parseCall("N0BBB-1"));
    QObject::connect(term, &TncTerminal::transmitFrame,
                     [&](const QByteArray& raw, const TxCoordinator::Request&) {
        if (auto f = ax25::Frame::decode(raw)) {
            peer.onFrameReceived(*f);
        }
    });
    QObject::connect(&peer, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        term->onAirFrame(raw);
    });

    Access::submitLine(dlg, QStringLiteral("MYCALL KI6BCJ-7"));
    Access::submitLine(dlg, QStringLiteral("C N0BBB-1"));
    QVERIFY(term->isConnected());
    QCOMPARE(term->mode(), TncTerminal::Mode::Converse);
    QCOMPARE(widget->mode(), TncTerminal::Mode::Converse);
    QVERIFY(!term->isConokEnabled());

    // Paste a converse block containing a lone escape line followed by CONOK ON.
    QApplication::clipboard()->setText(QStringLiteral("hello\n~\nCONOK ON"));
    widget->pasteClipboard();
    QVERIFY(!term->isConokEnabled());

    QTest::keyClick(widget, Qt::Key_Return);
    QCOMPARE(term->mode(), TncTerminal::Mode::Command);
    QVERIFY(!term->isConokEnabled());
}

void Ax25ConokDialogTest::radioDisconnectClearsStaleTerminalArm()
{
    RadioModel radio;
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    Ax25HfPacketDecodeDialog dlg(nullptr, &radio, nullptr);
    TncTerminal* term = Access::terminal(dlg);
    int txCount = 0;
    QObject::connect(term, &TncTerminal::transmitFrame,
                     [&](const QByteArray&, const TxCoordinator::Request& r) {
        if (r.valid()) {
            ++txCount;
        }
    });
    Access::emitConnectionState(radio, true);
    Access::submitLine(dlg, QStringLiteral("MYCALL KI6BCJ-7"));
    Access::submitLine(dlg, QStringLiteral("BYE"));
    QVERIFY(!Access::terminalTxProgramValid(dlg));
    QVERIFY(Access::armTerminal(dlg));
    QVERIFY(Access::terminalTxProgramValid(dlg));
    QCoreApplication::processEvents();
    const QByteArray sabm = ax25::Frame::makeU(parseCall("KI6BCJ-7"), parseCall("W7CALL-1"),
                                               ax25::FrameType::SABM, true, true).encode();
    term->onAirFrame(sabm);
    QCOMPARE(txCount, 0);
    Access::emitConnectionState(radio, false);
    QCoreApplication::processEvents();
    QVERIFY(!Access::terminalTxProgramValid(dlg));
}

void Ax25ConokDialogTest::radioDisconnectResetsLiveOutboundSession()
{
    RadioModel radio;
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    Ax25HfPacketDecodeDialog dlg(nullptr, &radio, nullptr);
    TncTerminal* term = Access::terminal(dlg);
    Ax25Connection peer;
    peer.setLocalAddress(parseCall("N0BBB-1"));
    QObject::connect(term, &TncTerminal::transmitFrame,
                     [&](const QByteArray& raw, const TxCoordinator::Request&) {
        if (auto f = ax25::Frame::decode(raw)) {
            peer.onFrameReceived(*f);
        }
    });
    QObject::connect(&peer, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
        term->onAirFrame(raw);
    });
    Access::emitConnectionState(radio, true);
    Access::submitLine(dlg, QStringLiteral("MYCALL KI6BCJ-7"));
    Access::submitLine(dlg, QStringLiteral("C N0BBB-1"));
    QVERIFY(term->isConnected());
    QVERIFY(!term->isConokEnabled());
    Access::emitConnectionState(radio, false);
    QCoreApplication::processEvents();
    QVERIFY(!term->isConnected());
    QVERIFY(!Access::terminalTxProgramValid(dlg));
}

void Ax25ConokDialogTest::monitorLineIsPlainText()
{
    RadioModel radio;
    Ax25HfPacketDecodeDialog dlg(nullptr, &radio, nullptr);
    Ax25DecodedFrame f;
    f.timestampUtc = QDateTime(QDate(2026, 12, 13), QTime(12, 34, 56), QTimeZone::UTC);
    f.source = QStringLiteral("N0CALL-1");
    f.destination = QStringLiteral("APRS");
    f.payloadText = QStringLiteral("a<b> & c");
    const QString line = Access::formatMonitor(dlg, f);
    QCOMPARE(line, QStringLiteral("12:34:56  RX  N0CALL-1 > APRS  a<b> & c"));
    f.source = QStringLiteral("\033[31m");
    QVERIFY(!Access::formatMonitor(dlg, f).contains(QChar(0x1b)));
}

int main(int argc, char** argv)
{
    const TestSettingsProfile settingsProfile(QStringLiteral("ax25_conok_dialog_test"));
    QApplication app(argc, argv);
    Ax25ConokDialogTest tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "ax25_conok_dialog_test.moc"
