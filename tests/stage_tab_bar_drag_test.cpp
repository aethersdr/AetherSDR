// AetherRX and AetherTX share one StageTabBar. Both columns accept drops, both
// windows can be open at once, and the drag payload is a bare stage id whose
// meaning depends entirely on which chain it came from:
//
//   RxChainStage{ Eq=1, Gate=2, Comp=3, Tube=4, Pudu=5 }
//   TxChainStage{ Gate=1, Eq=2, DeEss=3, Comp=4, Tube=5 }
//
// Every RX id is also a valid TX id. While the two columns were separate
// widgets they used different MIME types, by accident of having been written
// separately; folding them into one shared widget collapsed that into a single
// type, and a drag out of the AetherRX column then silently reordered the
// transmit chain — drag RX "Eq" (1) onto the TX bar and TX "Gate" (1) moved.
//
// The separation is now deliberate (the type carries the window prefix), which
// means it is the kind of thing a later edit can undo without noticing. This
// test is here so that edit fails.

#include "gui/StageTabBar.h"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QLayout>
#include <QMimeData>
#include <QPushButton>
#include <QtTest>

using namespace AetherSDR;

namespace {

// Ids as the two real enums number them, so a cross-window drop lands on a
// genuinely valid id in the receiving chain rather than being rejected as
// out of range for reasons that have nothing to do with the MIME type.
enum RxId { RxEq = 1, RxGate = 2, RxComp = 3 };
enum TxId { TxGate = 1, TxEq = 2, TxDeEss = 3 };

// A bar wired to a host that records any committed reorder.
struct Bar {
    explicit Bar(const QString& prefix, std::initializer_list<int> ids)
        : bar(prefix)
    {
        order = QVector<int>(ids);
        StageTabBar::Host host;
        host.isChainStage     = [](int) { return true; };
        host.stageEnabled     = [](int) { return true; };
        host.setStageEnabled  = [](int, bool) {};
        host.chainOrder       = [this]() { return order; };
        host.commitChainOrder = [this](const QVector<int>& o) {
            order = o;
            ++commits;
        };
        bar.setHost(host);
        int n = 0;
        for (int id : ids)
            bar.addStage(id, QStringLiteral("S%1").arg(++n));
        bar.resize(160, 300);
    }

    StageTabBar bar;
    QVector<int> order;
    int commits{0};
};

// Deliver a drag-enter then a drop carrying `payload` under `mime`, aimed at
// the bottom of the column so any accepted drop would have to move something.
bool deliverDrop(StageTabBar& bar, const QString& mime, int payload)
{
    QMimeData data;
    data.setData(mime, QByteArray::number(payload));

    const QPoint pos(bar.width() / 2, bar.height() - 10);
    QDragEnterEvent enter(QPointF(pos), Qt::MoveAction, &data,
                          Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&bar, &enter);

    QDropEvent drop(QPointF(pos), Qt::MoveAction, &data,
                    Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&bar, &drop);
    return drop.isAccepted();
}

} // namespace

class StageTabBarDragTest : public QObject {
    Q_OBJECT

private slots:
    void aBarAcceptsItsOwnWindowsDrag();
    void receiveColumnCannotReorderTheTransmitChain();
    void transmitColumnCannotReorderTheReceiveChain();
    void theTwoWindowsDoNotShareAMimeType();
    void keyboardMovesOnlyTheFocusedStage();
    void rowsKeepTheirHeightUnlessAskedToFit();
    void barsJoinNeighboringFixedRows();
};

void StageTabBarDragTest::aBarAcceptsItsOwnWindowsDrag()
{
    Bar tx(QStringLiteral("aetherTx"), { TxGate, TxEq, TxDeEss });
    QVERIFY(deliverDrop(tx.bar, tx.bar.dragMimeType(), TxGate));
    QCOMPARE(tx.commits, 1);
    // Dropped at the foot of the column, so the stage it carried is last.
    QCOMPARE(tx.order.last(), int(TxGate));
}

void StageTabBarDragTest::receiveColumnCannotReorderTheTransmitChain()
{
    // The exact reported gesture: RX "Eq" is id 1, and so is TX "Gate".
    Bar tx(QStringLiteral("aetherTx"), { TxGate, TxEq, TxDeEss });
    const QVector<int> before = tx.order;

    // The foreign type comes from a real RX bar, not from a copy of the
    // formula: if the two windows ever share a type again, this is the same
    // string the TX bar accepts, and the drop lands.
    Bar rx(QStringLiteral("aetherRx"), { RxEq, RxGate, RxComp });
    QVERIFY(!deliverDrop(tx.bar, rx.bar.dragMimeType(), RxEq));
    QCOMPARE(tx.commits, 0);
    QCOMPARE(tx.order, before);
}

void StageTabBarDragTest::transmitColumnCannotReorderTheReceiveChain()
{
    // The reverse direction was already rejected for ids 6 and 7, which is
    // what made the asymmetry easy to miss. Use an id that overlaps.
    Bar rx(QStringLiteral("aetherRx"), { RxEq, RxGate, RxComp });
    const QVector<int> before = rx.order;

    Bar tx(QStringLiteral("aetherTx"), { TxGate, TxEq, TxDeEss });
    QVERIFY(!deliverDrop(rx.bar, tx.bar.dragMimeType(), TxGate));
    QCOMPARE(rx.commits, 0);
    QCOMPARE(rx.order, before);
}

void StageTabBarDragTest::theTwoWindowsDoNotShareAMimeType()
{
    Bar rx(QStringLiteral("aetherRx"), { RxEq });
    Bar tx(QStringLiteral("aetherTx"), { TxGate });
    QVERIFY2(rx.bar.dragMimeType() != tx.bar.dragMimeType(),
             qPrintable(rx.bar.dragMimeType()));
}

void StageTabBarDragTest::keyboardMovesOnlyTheFocusedStage()
{
    Bar tx(QStringLiteral("aetherTx"), { TxGate, TxEq, TxDeEss });
    tx.bar.show();
    tx.bar.setCurrentStage(TxGate);
    auto* grip = tx.bar.findChild<QWidget*>(QStringLiteral("aetherTxGripS2"));
    QVERIFY(grip);
    QVERIFY(grip->focusPolicy() & Qt::TabFocus);
    grip->setFocus();

    QTest::keyClick(grip, Qt::Key_Up);
    QCOMPARE(tx.order, QVector<int>({TxEq, TxGate, TxDeEss}));
    QCOMPARE(tx.bar.currentStage(), int(TxGate));
    QVERIFY(grip->accessibleDescription().contains(QStringLiteral("Position 1 of 3")));

    QTest::keyClick(grip, Qt::Key_Up);
    QCOMPARE(tx.commits, 1);
    QTest::keyClick(grip, Qt::Key_Down, Qt::ShiftModifier | Qt::KeypadModifier);
    QCOMPARE(tx.commits, 1);
    QTest::keyClick(grip, Qt::Key_Down, Qt::KeypadModifier);
    QCOMPARE(tx.order, QVector<int>({TxGate, TxEq, TxDeEss}));
    QCOMPARE(tx.commits, 2);
}

void StageTabBarDragTest::rowsKeepTheirHeightUnlessAskedToFit()
{
    Bar rx(QStringLiteral("aetherRx"), {RxEq, RxGate, RxComp});
    Bar tx(QStringLiteral("aetherTx"), {TxGate, TxEq, TxDeEss});
    tx.bar.fitRows(3);
    for (Bar* b : {&rx, &tx}) {
        b->bar.layout()->setSizeConstraint(QLayout::SetNoConstraint);
        b->bar.show();
        b->bar.resize(180, 74);
        QApplication::processEvents();
    }
    QCOMPARE(rx.bar.findChild<QPushButton*>(QStringLiteral("aetherRxTabS1"))->height(), 30);
    QCOMPARE(tx.bar.findChild<QPushButton*>(QStringLiteral("aetherTxTabS1"))->height(), 18);
}

void StageTabBarDragTest::barsJoinNeighboringFixedRows()
{
    // A fixed row, two movable ones, then three fixed.
    StageTabBar bar(QStringLiteral("aetherTx"));
    StageTabBar::Host host;
    QVector<int> order{1, 2};
    host.isChainStage = [](int id) { return id == 1 || id == 2; };
    host.stageEnabled = [](int) { return true; };
    host.chainOrder = [&order] { return order; };
    host.commitChainOrder = [&order](const QVector<int>& next) { order = next; };
    bar.setHost(host);
    QVector<QWidget*> rows;
    for (int id = 0; id < 6; ++id) {
        bar.addStage(id, QStringLiteral("S%1").arg(id), false);
        rows << bar.findChild<QPushButton*>(QStringLiteral("aetherTxTabS%1").arg(id))->parentWidget();
    }
    bar.resize(180, 320);
    bar.show();
    QApplication::processEvents();
    const QImage shot = bar.grab().toImage();
    const qreal scale = shot.devicePixelRatio();
    // Something is drawn in the dots' columns, in the gap under a row.
    const auto joined = [&](int upper) {
        const int y = (rows[upper]->geometry().bottom() + rows[upper + 1]->geometry().top()) / 2;
        const auto at = [&](int x) { return shot.pixelColor(QPoint(int(x * scale), int(y * scale))); };
        const int left = rows[upper]->x();
        int marked = 0;
        for (int x = left; x < left + 12; ++x) { marked += at(x) != at(left + 13) ? 1 : 0; }
        return marked;
    };
    QCOMPARE(joined(0), 0);
    QCOMPARE(joined(1), 0);
    QCOMPARE(joined(2), 0);
    QVERIFY(joined(3) >= 2);
    QVERIFY(joined(4) >= 2);
}

QTEST_MAIN(StageTabBarDragTest)
#include "stage_tab_bar_drag_test.moc"
