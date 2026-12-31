// The second antenna's IQ source (#8354): what the radio reports about its
// panadapter and the slice on it never reaches the model. The report order and
// fields are those of a FLEX-8600, firmware 4.3.19 (2026-12-31).

#include "PanControlTestFixture.h"
#include "TestSettingsProfile.h"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QtTest>

using namespace AetherSDR;

namespace {

const QString kMine = QStringLiteral("0x40000000");
const QString kHidden = QStringLiteral("0x40000001");
const QString kHiddenFall = QStringLiteral("0x42000001");
using Fields = QMap<QString, QString>;

struct Radio : PanControlFixture {
    int answers{0};
    RadioControlReply reply{RadioControlReply::Kind::Failed};
    QString source;

    Radio()
    {
        backend->setDaxTxClientHandleProviderForTest([] { return 0x71u; });
        publish(kMine, QStringLiteral("0x42000000"));
        slice(0, kMine, true, true);
        clear();
    }
    ReceiveDispatch start()
    {
        return backend->requestAntennaIq({7.2, 0.2, QStringLiteral("ANT2"), 8, 4},
            [this](const RadioControlReply& result, const QString& id) {
                ++answers; reply = result; source = id;
            });
    }
    void slice(int id, const QString& pan, bool tx, bool active)
    {
        status(QStringLiteral("slice %1").arg(id),
               {{"in_use", "1"}, {"client_handle", "0x71"}, {"pan", pan}, {"RF_frequency", "7.200000"},
                {"mode", "USB"}, {"tx", tx ? "1" : "0"}, {"active", active ? "1" : "0"}});
    }
    void hiddenPanReports()
    {
        status(QStringLiteral("display pan %1").arg(kHidden), {{"noise_floor_position", "75"}});
        status(QStringLiteral("display pan %1").arg(kHidden),
               {{"client_handle", "0x71"}, {"center", "14.1"}, {"bandwidth", "0.2"}, {"waterfall", kHiddenFall}});
        status(QStringLiteral("display waterfall %1").arg(kHiddenFall),
               {{"client_handle", "0x71"}, {"panadapter", kHidden}});
        status(QStringLiteral("display pan %1").arg(kHidden), {{"center", "14.1"}});
    }
    void hiddenSliceReports()
    {
        status(QStringLiteral("slice 0"), {{"active", "0"}});
        status(QStringLiteral("slice 1"), {{"agc_threshold_mode", "manual"}});
        status(QStringLiteral("slice 1"), {{"mode", "USB"}, {"filter_lo", "100"}, {"filter_hi", "2800"}});
        slice(0, kMine, true, false);
        slice(1, kHidden, false, true);
        slice(1, kHidden, false, true);
    }
    void sliceGone()
    {
        status(QStringLiteral("slice 0"), {{"active", "1"}});
        status(QStringLiteral("slice 1"), {{"in_use", "0"}, {"tx", "0"}, {"active", "0"}});
    }
    int find(const QString& command) const { return static_cast<int>(backend->commands().indexOf(command)); }
    void accept(const QString& command, const QString& body = {})
    {
        const int at = find(command);
        QVERIFY2(at >= 0, qPrintable(command + " was not sent"));
        backend->answer(at, {RadioControlReply::Kind::Accepted, 0, body});
    }
    void acceptSetUp()
    {
        for (const char* set : {"rxant=ANT2", "center=7.200000 bandwidth=0.200000", "rfgain=8", "fps=1", "daxiq_channel=4"})
            accept(QStringLiteral("display pan set %1 %2").arg(kHidden, QLatin1String(set)));
    }
    void running()
    {
        QCOMPARE(start(), ReceiveDispatch::Dispatched);
        hiddenPanReports();
        hiddenSliceReports();
        accept(kCreate, kHidden + ',' + kHiddenFall);
        sliceGone();
        acceptSetUp();
    }
    static inline const QString kCreate = QStringLiteral("display panafall create x=100 y=100");
};

} // namespace

class FlexAntennaIqSourceTest : public QObject {
    Q_OBJECT

private slots:
    void nothingOfItReachesTheModel_data()
    {
        QTest::addColumn<bool>("replyFirst");
        QTest::newRow("reports first, as measured") << false;
        QTest::newRow("reply first") << true;
    }
    void nothingOfItReachesTheModel()
    {
        QFETCH(bool, replyFirst);
        Radio r;
        QSignalSpy panAdded(&r.radio, &RadioModel::panadapterAdded);
        QSignalSpy panRemoved(&r.radio, &RadioModel::panadapterRemoved);
        QSignalSpy sliceAdded(&r.radio, &RadioModel::sliceAdded);
        QSignalSpy sliceRemoved(&r.radio, &RadioModel::sliceRemoved);
        QSignalSpy active(r.radio.slice(0), &SliceModel::activeChanged);
        const auto same = [&] {
            return r.radio.panadapters().size() == 1 && !r.radio.panadapter(kHidden)
                && r.radio.activePanadapter() == r.radio.panadapter(kMine)
                && r.radio.slices().size() == 1 && r.radio.slice(0)->isTxSlice();
        };

        QCOMPARE(r.start(), ReceiveDispatch::Dispatched);
        QCOMPARE(r.backend->commands(), QStringList{Radio::kCreate});
        if (replyFirst) r.accept(Radio::kCreate, kHidden + ',' + kHiddenFall);
        r.hiddenPanReports();
        QVERIFY(same());
        r.hiddenSliceReports();
        QVERIFY(same());
        // Removed at first sight, once, and with no other command to it.
        QCOMPARE(r.backend->commands().filter(QStringLiteral("slice ")), QStringList{QStringLiteral("slice remove 1")});
        if (!replyFirst) r.accept(Radio::kCreate, kHidden + ',' + kHiddenFall);
        r.sliceGone();
        QVERIFY(same());
        QCOMPARE(active.count(), 0);
        QVERIFY(r.radio.slice(0)->isActive());
        QCOMPARE(r.answers, 0);
        r.acceptSetUp();
        QCOMPARE(r.answers, 1);
        QCOMPARE(r.reply.kind, RadioControlReply::Kind::Accepted);
        QCOMPARE(r.source, kHidden);

        r.backend->releaseAntennaIq();
        r.accept(QStringLiteral("display panafall remove %1").arg(kHidden));
        r.remove(kHidden);
        r.status(QStringLiteral("display waterfall %1 removed").arg(kHiddenFall), {});
        QVERIFY(same());
        QCOMPARE(panAdded.count() + panRemoved.count() + sliceAdded.count() + sliceRemoved.count(), 0);
        QCOMPARE(r.radio.displayInventoryReport().orphanPanCount, 0);
    }

    void thePanadapterOfTheOperatorWaitsItsTurn()
    {
        Radio r;
        PanadapterModel* mine = nullptr;
        QCOMPARE(r.start(), ReceiveDispatch::Dispatched);
        QCOMPARE(r.radio.requestPanCreation(&r.radio, [&](const RadioControlReply&, PanadapterModel* pan) { mine = pan; }, false),
                 ReceiveDispatch::Dispatched);  // not refused
        QCOMPARE(r.backend->commands().filter(QStringLiteral("create")).size(), 1);
        r.hiddenPanReports();
        const auto creations = [&] { return r.backend->commands().count(Radio::kCreate); };
        QCOMPARE(creations(), 2);
        const QString theirs = QStringLiteral("0x40000002");
        r.publish(theirs);
        r.backend->answer(r.backend->commands().lastIndexOf(Radio::kCreate),
                          {RadioControlReply::Kind::Accepted, 0, theirs});
        QVERIFY(mine && mine->panId() == theirs);
        QCOMPARE(r.radio.panadapters().size(), 2);
    }

    void itWaitsForThePanadapterOfTheOperator()
    {
        Radio r;
        r.radio.requestPanCreation(&r.radio, {}, false);
        QCOMPARE(r.start(), ReceiveDispatch::Dispatched);
        QCOMPARE(r.backend->commands().count(Radio::kCreate), 1);
        const QString theirs = QStringLiteral("0x40000002");
        r.publish(theirs);
        r.accept(Radio::kCreate, theirs);
        QCOMPARE(r.backend->commands().count(Radio::kCreate), 2);
        QVERIFY(r.radio.panadapter(theirs));
    }

    void anotherClientsPanadapterIsLeftAlone()
    {
        Radio r;
        QCOMPARE(r.start(), ReceiveDispatch::Dispatched);
        QSignalSpy seen(r.backend, &IRadioBackend::displayObserved);
        const QString foreign = QStringLiteral("display pan 0x40000003");
        r.status(foreign, {{"noise_floor_position", "75"}});
        QCOMPARE(seen.count(), 0);
        r.status(foreign, {{"client_handle", "0x99"}, {"center", "3.7"}, {"bandwidth", "0.2"}});
        QCOMPARE(seen.count(), 2);  // both, in order
        r.hiddenPanReports();
        QCOMPARE(seen.count(), 2);
        QCOMPARE(r.radio.panadapters().size(), 1);
    }

    void turnedOffHalfWayItIsStillRemoved()
    {
        Radio r;
        r.start();
        r.backend->releaseAntennaIq();
        r.hiddenPanReports();
        r.hiddenSliceReports();
        r.accept(Radio::kCreate, kHidden + ',' + kHiddenFall);
        QVERIFY(r.find(QStringLiteral("display panafall remove %1").arg(kHidden)) >= 0);
        QVERIFY(r.backend->commands().filter(QStringLiteral("display pan set")).isEmpty());
        QCOMPARE(r.answers, 0);
        r.remove(kHidden);
        QCOMPARE(r.radio.panadapters().size(), 1);
        r.clear();
        QCOMPARE(r.start(), ReceiveDispatch::Dispatched);  // free again
    }

    void refusalsAreReported()
    {
        {
            Radio r;  // no panadapter free
            r.start();
            r.backend->answer(0, {RadioControlReply::Kind::Refused, 0x50000003, {}});
            QCOMPARE(r.answers, 1);
            QVERIFY(r.reply.kind != RadioControlReply::Kind::Accepted && r.source.isEmpty());
            r.clear();
            QCOMPARE(r.start(), ReceiveDispatch::Dispatched);
        }
        {
            Radio r;  // the antenna is refused: nothing stays behind
            r.start();
            r.hiddenPanReports();
            r.accept(Radio::kCreate, kHidden + ',' + kHiddenFall);
            r.backend->answer(r.find(QStringLiteral("display pan set %1 rxant=ANT2").arg(kHidden)),
                              {RadioControlReply::Kind::Refused, 0x50000016, {}});
            QCOMPARE(r.answers, 1);
            QVERIFY(r.reply.kind != RadioControlReply::Kind::Accepted);
            QVERIFY(r.find(QStringLiteral("display panafall remove %1").arg(kHidden)) >= 0);
        }
    }

    void itSaysWhenItEnds()
    {
        {
            Radio r;
            QSignalSpy lost(r.backend, &IRadioBackend::antennaIqLost);
            r.running();
            r.remove(kHidden);
            QCOMPARE(lost.count(), 1);
            QCOMPARE(r.radio.panadapters().size(), 1);
        }
        {
            Radio r;
            QSignalSpy lost(r.backend, &IRadioBackend::antennaIqLost);
            r.running();
            emit r.backend->connectionSessionStarting(2);
            QCOMPARE(lost.count(), 1);
            QCOMPARE(r.backend->retuneAntennaIq(7.1), ReceiveDispatch::Unsupported);
        }
    }

    void itFollowsTheFrequency()
    {
        Radio r;
        QCOMPARE(r.backend->retuneAntennaIq(7.1), ReceiveDispatch::Unsupported);
        r.running();
        r.clear();
        QCOMPARE(r.backend->retuneAntennaIq(7.1), ReceiveDispatch::Dispatched);
        QCOMPARE(r.backend->commands(), QStringList{QStringLiteral("display pan set %1 center=7.100000").arg(kHidden)});
    }

    void aSliceTheOperatorMakesActiveStaysActive()
    {
        Radio r;
        r.slice(2, kMine, false, false);
        r.start();
        r.hiddenPanReports();
        r.hiddenSliceReports();
        r.status(QStringLiteral("slice 2"), {{"active", "1"}});  // meanwhile
        r.status(QStringLiteral("slice 1"), {{"in_use", "0"}, {"active", "0"}});
        QVERIFY(r.radio.slice(2)->isActive());
        QVERIFY(!r.radio.slice(0)->isActive());
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("flex-antenna-iq-source"));
    QCoreApplication app(argc, argv);
    if (!profile.isValid()) return 1;
    FlexAntennaIqSourceTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "flex_antenna_iq_source_test.moc"
