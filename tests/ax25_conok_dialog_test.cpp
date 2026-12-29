#include "gui/Ax25HfPacketDecodeDialog.h"

#include "TestSettingsProfile.h"
#include "core/pms/PmsMailbox.h"
#include "core/tnc/AgwpeFraming.h"
#include "core/tnc/AgwpeServer.h"
#include "core/tnc/AgwpeService.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25DecodedFrame.h"
#include "core/tnc/Ax25Connection.h"
#include "core/tnc/TncTerminal.h"
#include "gui/TncTerminalWidget.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "core/backends/SliceDelta.h"
#include "models/TxController.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QLineEdit>
#include <QHostAddress>
#include <QSignalSpy>
#include <QTcpSocket>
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
    static AgwpeService* agwpe(Ax25HfPacketDecodeDialog& dlg) { return dlg.m_agwpe; }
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

    static void applyDecodeEnabled(Ax25HfPacketDecodeDialog& dlg, bool on)
    {
        dlg.applyDecodeEnabled(on);
    }

    // The window's TX-queue hooks, which every link (the AGWPE one included)
    // is paced by.
    static void notifyLinksTxStarted(Ax25HfPacketDecodeDialog& dlg, const QByteArray& raw)
    {
        dlg.notifyLinksTxStarted(raw);
    }

    static void notifyLinksTxCompleted(Ax25HfPacketDecodeDialog& dlg, const QByteArray& raw)
    {
        dlg.notifyLinksTxCompleted(raw);
    }

    static void handleAgwpeTransmit(Ax25HfPacketDecodeDialog& dlg, const QByteArray& raw,
                                    const TxCoordinator::Request& input)
    {
        dlg.handleAgwpeTransmit(raw, input);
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
    void agwpeYieldsToTerminalAndMailbox();
    void agwpeDroppedSessionVoidsQueuedFrames();
    void agwpeQueuedFramesFollowTheSlice();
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

// RFC #7715 ruling, conditions 2 and 4, as the AetherModem window wires them:
// the AGWPE host does not answer a callsign the Mailbox answers, or the
// Terminal's while CONOK is on, and its connects are refused while the
// Terminal or the Mailbox has a session.
void Ax25ConokDialogTest::agwpeYieldsToTerminalAndMailbox()
{
    RadioModel radio;
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    Ax25HfPacketDecodeDialog dlg(nullptr, &radio, nullptr);
    AgwpeService* agwpe = Access::agwpe(dlg);
    TncTerminal* term = Access::terminal(dlg);
    PmsMailbox* pms = Access::pms(dlg);
    QVERIFY(agwpe != nullptr);
    const ax25::Address mailboxCall = parseCall("KI6BCJ-10");
    const ax25::Address mailboxAlias = parseCall("AETBBS");
    const ax25::Address terminalCall = parseCall("KI6BCJ-7");

    QVERIFY(agwpe->inboundOwnerReason(mailboxCall).isEmpty());
    Access::pmsListenEdit(dlg)->setText(QStringLiteral("KI6BCJ-10"));
    Access::pmsAliasEdit(dlg)->setText(QStringLiteral("AETBBS"));
    Access::setPmsEnabled(dlg, true);
    QVERIFY(pms->isEnabled());
    QCOMPARE(agwpe->inboundOwnerReason(mailboxCall), QStringLiteral("the Mailbox"));
    QCOMPARE(agwpe->inboundOwnerReason(mailboxAlias), QStringLiteral("the Mailbox"));
    QVERIFY(agwpe->inboundOwnerReason(terminalCall).isEmpty());

    Access::submitLine(dlg, QStringLiteral("MYCALL KI6BCJ-7"));
    Access::submitLine(dlg, QStringLiteral("CONOK ON"));
    QVERIFY(term->isConokEnabled());
    QCOMPARE(agwpe->inboundOwnerReason(terminalCall), QStringLiteral("the Terminal (CONOK is on)"));
    Access::submitLine(dlg, QStringLiteral("CONOK OFF"));
    QVERIFY(!term->isConokEnabled());
    QVERIFY(agwpe->inboundOwnerReason(terminalCall).isEmpty());

    // A caller connects to the Mailbox.
    QVERIFY(agwpe->otherSessionReason().isEmpty());
    pms->onAirFrame(ax25::Frame::makeU(mailboxCall, parseCall("N0CAL-1"), ax25::FrameType::SABM,
                                       true, true).encode());
    QCOMPARE(agwpe->otherSessionReason(), QStringLiteral("the Mailbox has a session with N0CAL-1"));
    pms->onAirFrame(ax25::Frame::makeU(mailboxCall, parseCall("N0CAL-1"), ax25::FrameType::DISC,
                                       true, true).encode());
    QVERIFY(agwpe->otherSessionReason().isEmpty());

    // The Terminal dials a BBS.
    Ax25Connection peer;
    peer.setLocalAddress(parseCall("N0BBB-1"));
    QObject::connect(term, &TncTerminal::transmitFrame,
                     [&](const QByteArray& raw, const TxCoordinator::Request&) {
        if (auto f = ax25::Frame::decode(raw)) {
            peer.onFrameReceived(*f);
        }
    });
    const QMetaObject::Connection peerToTerminal =
        QObject::connect(&peer, &Ax25Connection::sendFrame, [&](const QByteArray& raw) {
            term->onAirFrame(raw);
        });
    Access::emitConnectionState(radio, true);
    Access::submitLine(dlg, QStringLiteral("C N0BBB-1"));
    QVERIFY(term->isConnected());
    QCOMPARE(agwpe->otherSessionReason(), QStringLiteral("the Terminal has a session"));

    // The BBS stops answering, so the Terminal's DISC goes unacknowledged and
    // its link keeps retrying it: still busy, or auto setup would change the
    // baud and mode under those retries.
    QObject::disconnect(peerToTerminal);
    term->link()->disconnect();
    QCOMPARE(term->link()->state(), Ax25Connection::State::Disconnecting);
    QVERIFY(!term->isConnected());
    QCOMPARE(agwpe->otherSessionReason(), QStringLiteral("the Terminal is disconnecting"));
    term->link()->reset();
    QVERIFY(agwpe->otherSessionReason().isEmpty());
}

// RFC #7715 condition 1, through the real service and transmit authority: a
// frame the session already handed to the transmit queue (CSMA can hold it for
// up to a minute) must not key after the session is dropped for a retune.
void Ax25ConokDialogTest::agwpeDroppedSessionVoidsQueuedFrames()
{
    RadioModel radio;
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    AgwpeService svc;
    std::shared_ptr<TxController> lastController;
    svc.setTxControllerFactory([&radio, &lastController] {
        lastController = std::make_shared<TxController>(&radio, TransmitModel::PttSource::Dax);
        return lastController;
    });
    AgwpeTxSlice slice;
    slice.attached = true;
    slice.isTxSlice = true;
    slice.letter = QStringLiteral("A");
    slice.frequencyMhz = 144.990;
    slice.mode = QStringLiteral("DFM");
    slice.baud = 1200;
    svc.setTxSliceProvider([&slice] { return slice; });
    svc.setTransmitArmed(true);
    constexpr quint16 kPort = 18003;
    svc.setPort(kPort);
    if (!svc.setEnabled(true))
        QSKIP("cannot listen on the loopback test port");

    QList<TxCoordinator::Request> queued; // what the window would put in its TX queue
    QObject::connect(&svc, &AgwpeService::transmitFrame,
                     [&](const QByteArray&, const TxCoordinator::Request& input) {
        queued.append(input);
    });

    QTcpSocket pat;
    pat.connectToHost(QHostAddress::LocalHost, kPort);
    QVERIFY(pat.waitForConnected(3000));
    pat.write(agwpe::encode({0, 'X', 0, QStringLiteral("N0PAT"), {}, {}}));
    pat.write(agwpe::encode({0, 'C', 0, QStringLiteral("N0PAT"), QStringLiteral("N0GW-10"), {}}));
    pat.flush();
    QTRY_VERIFY(!queued.isEmpty()); // the SABM
    QVERIFY(queued.first().valid());
    QVERIFY(svc.server()->sessionActive());

    slice.frequencyMhz = 145.010; // the operator retunes while the SABM waits
    svc.channelChanged();
    QVERIFY(!svc.server()->sessionActive());
    QVERIFY2(!queued.first().valid(), "the queued SABM lost its authority with the session");

    // The client keeps transmit authority for its next session.
    queued.clear();
    pat.write(agwpe::encode({0, 'C', 0, QStringLiteral("N0PAT"), QStringLiteral("N0GW-10"), {}}));
    pat.flush();
    QTRY_VERIFY(!queued.isEmpty());
    QVERIFY(queued.first().valid());

    // An operator Stop (or a radio session reset) voids the client's authority
    // for good. Here it lands during a session, which a retune then drops.
    QVERIFY(svc.server()->sessionActive());
    QVERIFY(lastController);
    lastController->invalidate();
    slice.frequencyMhz = 145.030;
    svc.channelChanged();
    QVERIFY(!svc.server()->sessionActive());

    // A station calling the client now is left to others: the link could not
    // key its UA, and the client would be told it is connected. The caller
    // does not restore the client's authority, and neither does the dropped
    // session, a disarm and re-arm, or the modem going off.
    const QByteArray inboundSabm = ax25::Frame::makeU(parseCall("N0PAT"), parseCall("N0CAL-2"),
                                                      ax25::FrameType::SABM, true, true).encode();
    QVERIFY2(!svc.offerFrame(inboundSabm, true), "an inbound call is not claimed without authority");
    QVERIFY(!svc.server()->sessionActive());
    QVERIFY2(svc.statusSummary().contains(QStringLiteral("inbound calls not answered")),
             qPrintable(svc.statusSummary()));
    svc.setTransmitArmed(false);
    svc.setTransmitArmed(true);
    svc.modemTurnedOff();
    QVERIFY2(!svc.offerFrame(inboundSabm, true), "only the client's own dial restores authority");

    // The next dial is a deliberate act and gets fresh authority, instead of
    // being accepted and then having every frame dropped.
    queued.clear();
    pat.write(agwpe::encode({0, 'C', 0, QStringLiteral("N0PAT"), QStringLiteral("N0GW-10"), {}}));
    pat.flush();
    QTRY_VERIFY(!queued.isEmpty());
    QVERIFY2(queued.first().valid(), "a dial after an operator Stop gets fresh transmit authority");
    QVERIFY(!svc.statusSummary().contains(QStringLiteral("inbound calls not answered")));
    svc.setEnabled(false);
}

// Review round 2 (Nigel G0JKN's table, ON8ST, triage): through the real
// window and a real slice, every frame the client queued loses its authority
// when the channel it was queued for changes, with or without a session, and
// switching the modem off drops the session.
void Ax25ConokDialogTest::agwpeQueuedFramesFollowTheSlice()
{
    RadioModel radio;
    Access::setRadioSerial(radio, QStringLiteral("RAD-A"));
    Ax25HfPacketDecodeDialog dlg(nullptr, &radio, nullptr);
    SliceModel slice(0);
    {
        SliceDelta d;
        d.letter = QStringLiteral("A");
        d.frequency = 144.990;
        d.mode = QStringLiteral("DFM");
        d.txSlice = true;
        slice.applyChanges(d);
    }
    dlg.setAttachedSlice(&slice);
    AgwpeService* svc = Access::agwpe(dlg);
    QVERIFY(svc != nullptr);
    // Paced by the real TX queue, like the Terminal and Mailbox links.
    QVERIFY(svc->server()->link()->externalTxPacing());
    QVERIFY(svc->server()->link()->deferUnpolledReject());
    svc->setTransmitArmed(true);
    constexpr quint16 kPort = 18004;
    svc->setPort(kPort);
    if (!svc->setEnabled(true))
        QSKIP("cannot listen on the loopback test port");

    QList<QPair<QByteArray, TxCoordinator::Request>> queued;
    QObject::connect(svc, &AgwpeService::transmitFrame,
                     [&](const QByteArray& raw, const TxCoordinator::Request& input) {
        queued.append({raw, input});
    });
    QTcpSocket pat;
    pat.connectToHost(QHostAddress::LocalHost, kPort);
    QVERIFY(pat.waitForConnected(3000));
    QByteArray fromServer;
    QObject::connect(&pat, &QTcpSocket::readyRead, [&] { fromServer += pat.readAll(); });
    auto send = [&](const agwpe::Frame& f) { pat.write(agwpe::encode(f)); pat.flush(); };
    auto dialAndWait = [&] {
        queued.clear();
        send({0, 'C', 0, QStringLiteral("N0PAT"), QStringLiteral("N0GW-10"), {}});
        QTRY_VERIFY(!queued.isEmpty());
    };
    auto retune = [&](double mhz) {
        SliceDelta d;
        d.frequency = mhz;
        slice.applyChanges(d);
    };
    send({0, 'X', 0, QStringLiteral("N0PAT"), {}, {}});

    // 1. The operator makes another slice the TX slice while the SABM waits.
    dialAndWait();
    QVERIFY(queued.first().second.valid());
    {
        SliceDelta d;
        d.txSlice = false;
        slice.applyChanges(d); // txSliceChanged, as the radio reports it
    }
    QVERIFY(!svc->server()->sessionActive());
    QVERIFY2(!queued.first().second.valid(), "the SABM must not take TX back and key");
    QTRY_VERIFY(fromServer.contains("is not the TX slice"));
    {
        SliceDelta d;
        d.txSlice = true;
        slice.applyChanges(d);
    }

    // 2. A beacon, then a retune, with no session at all.
    queued.clear();
    send({0, 'M', 0xF0, QStringLiteral("N0PAT"), QStringLiteral("IDENT"), QByteArray("beacon")});
    QTRY_VERIFY(!queued.isEmpty());
    QVERIFY(queued.first().second.valid());
    retune(145.010);
    QVERIFY2(!queued.first().second.valid(), "the queued beacon must not key on the new frequency");

    // 3. The peer disconnects; our closing UA waits; then a retune.
    dialAndWait();
    svc->offerFrame(ax25::Frame::makeU(parseCall("N0PAT"), parseCall("N0GW-10"), ax25::FrameType::UA,
                                       true, false).encode(), true);
    QTRY_VERIFY(svc->server()->link()->isConnected());
    queued.clear();
    svc->offerFrame(ax25::Frame::makeU(parseCall("N0PAT"), parseCall("N0GW-10"), ax25::FrameType::DISC,
                                       true, true).encode(), true);
    QTRY_VERIFY(!queued.isEmpty()); // the UA to the DISC
    const auto closing = ax25::Frame::decode(queued.first().first);
    QVERIFY(closing && closing->type == ax25::FrameType::UA);
    QVERIFY(queued.first().second.valid());
    QTRY_VERIFY(!svc->server()->sessionActive());
    retune(145.030);
    QVERIFY2(!queued.first().second.valid(), "the closing UA must not key on the new frequency");

    // 4. XIT is turned on during a session: the transmit frequency moves.
    dialAndWait();
    QVERIFY(svc->server()->sessionActive());
    fromServer.clear();
    {
        SliceDelta d;
        d.xitOn = true;
        d.xitFreq = 250;
        slice.applyChanges(d);
    }
    QVERIFY2(!svc->server()->sessionActive(), "an XIT change drops the AGWPE session");
    QVERIFY2(!queued.first().second.valid(), "and voids the SABM still waiting");
    QTRY_VERIFY(fromServer.contains("changed XIT from 0 to 250 Hz"));
    {
        SliceDelta d;
        d.xitOn = false;
        slice.applyChanges(d);
    }

    // 5. A frame the window refuses (here: no radio audio in the test) is
    // reported to the link as dropped, so T1 retries it promptly instead of
    // waiting out the queued-frame watchdog (over a minute).
    dialAndWait();
    const int t1Ms = svc->server()->link()->effectiveT1Ms();
    QTRY_VERIFY_WITH_TIMEOUT(queued.size() >= 2, t1Ms + 3000);
    {
        const auto retry = ax25::Frame::decode(queued.at(1).first);
        QVERIFY(retry && retry->type == ax25::FrameType::SABM);
    }
    retune(145.050); // ends that session
    QVERIFY(!svc->server()->sessionActive());

    // 6. A frame the window sends is reported to the link as completed: T1
    // then runs from the end of the transmission, not from the watchdog.
    QVERIFY(QObject::disconnect(svc, &AgwpeService::transmitFrame, &dlg, nullptr));
    dialAndWait();
    const_cast<Ax25Connection*>(svc->server()->link())->setRetryTimeoutMs(1000);
    const QByteArray sabm = queued.first().first;
    Access::notifyLinksTxStarted(dlg, sabm);
    Access::notifyLinksTxCompleted(dlg, sabm);
    QTRY_VERIFY_WITH_TIMEOUT(queued.size() >= 2, 4000);
    QCOMPARE(queued.at(1).first, sabm); // T1 expired: the SABM again
    QObject::connect(svc, &AgwpeService::transmitFrame, &dlg,
            [&dlg](const QByteArray& raw, const TxCoordinator::Request& input) {
        Access::handleAgwpeTransmit(dlg, raw, input);
    });
    retune(145.070); // ends that session
    QVERIFY(!svc->server()->sessionActive());

    // 7. The modem is switched off while the SABM waits.
    dialAndWait();
    QVERIFY(queued.first().second.valid());
    fromServer.clear();
    Access::applyDecodeEnabled(dlg, false);
    QVERIFY2(!svc->server()->sessionActive(), "switching the modem off drops the AGWPE session");
    QVERIFY2(!queued.first().second.valid(), "and voids the SABM still waiting");
    QTRY_VERIFY(fromServer.contains("the modem was turned off"));

    // 8. With the modem off, a frame the client queues anyway is refused by
    // the window: it cannot hear the channel or the answer.
    QStringList activity;
    QObject::connect(svc, &AgwpeService::activity, [&](const QString& line) { activity << line; });
    queued.clear();
    send({0, 'M', 0xF0, QStringLiteral("N0PAT"), QStringLiteral("IDENT"), QByteArray("beacon")});
    QTRY_VERIFY(!queued.isEmpty());
    QTRY_VERIFY2(activity.contains(QStringLiteral("AGWPE TX dropped: the modem is off.")),
                 qPrintable(activity.join(QLatin1Char('\n'))));

    svc->setEnabled(false);
    dlg.setAttachedSlice(nullptr);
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
