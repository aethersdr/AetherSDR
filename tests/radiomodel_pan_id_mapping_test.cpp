#include "TestSettingsProfile.h"
#include "core/backends/IRadioBackend.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QtTest>

#include <array>
#include <cstddef>

using namespace AetherSDR;

class RadioModelPanIdMappingTest : public QObject
{
    Q_OBJECT

private slots:
    void flexIdsPassThrough();
    void opaqueIdsRoundTripAndReuseRetiredSlot();
    void replacingBackendClearsBothDirections();
};

void RadioModelPanIdMappingTest::flexIdsPassThrough()
{
    RadioModel model;
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("flex")));
    const QString id = QStringLiteral("0x40000001");
    QCOMPARE(model.backendPanIdForTest(id), id);
}

void RadioModelPanIdMappingTest::opaqueIdsRoundTripAndReuseRetiredSlot()
{
    RadioModel model;
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    IRadioBackend& backend = *model.backend();
    QVERIFY(!backend.isConnected());

    const std::array backendIds{QStringLiteral("hl2-3"), QStringLiteral("receiver/B"),
                                QStringLiteral("hl2-0"), QStringLiteral("receiver/A")};
    const std::array neutralIds{QStringLiteral("0xe1000000"), QStringLiteral("0xe1000001"),
                                QStringLiteral("0xe1000002"), QStringLiteral("0xe1000003")};
    for (std::size_t i = 0; i < backendIds.size(); ++i) {
        backend.panCenterBandwidthChanged(backendIds[i], 14.0 + static_cast<double>(i), 0.048);
        const PanadapterModel* pan = model.panadapter(neutralIds[i]);
        QVERIFY(pan);
        QCOMPARE(pan->centerMhz(), 14.0 + static_cast<double>(i));
        QCOMPARE(model.receiveControlPanId(pan->panId()).value_or(QString{}), backendIds[i]);
    }
    QCOMPARE(model.panadapters().size(), qsizetype{4});

    backend.panCenterBandwidthChanged(backendIds[2], 18.0, 0.096);
    QCOMPARE(model.panadapter(neutralIds[2])->centerMhz(), 18.0);
    QCOMPARE(model.panadapter(neutralIds[0])->centerMhz(), 14.0);
    QCOMPARE(model.panadapters().size(), qsizetype{4});

    QSignalSpy removed(&model, &RadioModel::panadapterRemoved);
    backend.panRemoved(backendIds[1]);
    QCOMPARE(removed.size(), qsizetype{1});
    QCOMPARE(removed.first().first().toString(), neutralIds[1]);
    QVERIFY(!model.panadapter(neutralIds[1]));
    QVERIFY(!model.receiveControlPanId(neutralIds[1]));
    QCOMPARE(model.backendPanIdForTest(neutralIds[1]), neutralIds[1]);

    const QString replacement = QStringLiteral("receiver/C");
    backend.panCenterBandwidthChanged(replacement, 20.0, 0.192);
    const PanadapterModel* pan = model.panadapter(neutralIds[1]);
    QVERIFY(pan);
    QCOMPARE(pan->centerMhz(), 20.0);
    QCOMPARE(pan->bandwidthMhz(), 0.192);
    QCOMPARE(model.receiveControlPanId(neutralIds[1]).value_or(QString{}), replacement);
    QCOMPARE(model.panadapter(neutralIds[3])->centerMhz(), 17.0);
    QCOMPARE(model.receiveControlPanId(neutralIds[3]).value_or(QString{}), backendIds[3]);
    QCOMPARE(model.panadapters().size(), qsizetype{4});

    const QString fifth = QStringLiteral("0xe1000004");
    backend.panCenterBandwidthChanged(backendIds[1], 21.0, 0.048);
    QVERIFY(model.panadapter(fifth));
    QCOMPARE(model.receiveControlPanId(fifth).value_or(QString{}), backendIds[1]);
    QCOMPARE(model.panadapter(neutralIds[1])->centerMhz(), 20.0);
    QCOMPARE(model.receiveControlPanId(neutralIds[1]).value_or(QString{}), replacement);

    for (const QString& unknown : {QString{}, QStringLiteral("0x40000000"),
                                  QStringLiteral("0xe1000009"), QStringLiteral("unmapped")}) {
        QCOMPARE(model.backendPanIdForTest(unknown), unknown);
        QVERIFY(!model.receiveControlPanId(unknown));
    }
}

void RadioModelPanIdMappingTest::replacingBackendClearsBothDirections()
{
    RadioModel model;
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    const QString previous = QStringLiteral("previous");
    const QString first = QStringLiteral("0xe1000000");
    model.backend()->panCenterBandwidthChanged(previous, 14.250, 0.048);
    QCOMPARE(model.receiveControlPanId(first).value_or(QString{}), previous);

    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    QVERIFY(model.panadapters().isEmpty());
    QCOMPARE(model.backendPanIdForTest(first), first);
    const QString replacement = QStringLiteral("current");
    model.backend()->panCenterBandwidthChanged(replacement, 7.074, 0.048);
    const PanadapterModel* pan = model.panadapter(first);
    QVERIFY(pan);
    QCOMPARE(pan->centerMhz(), 7.074);
    QCOMPARE(model.receiveControlPanId(first).value_or(QString{}), replacement);

    const QString second = QStringLiteral("0xe1000001");
    model.backend()->panCenterBandwidthChanged(previous, 10.1, 0.048);
    QVERIFY(model.panadapter(second));
    QCOMPARE(model.receiveControlPanId(second).value_or(QString{}), previous);
    QCOMPARE(model.panadapter(first)->centerMhz(), 7.074);
    QCOMPARE(model.receiveControlPanId(first).value_or(QString{}), replacement);
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("radiomodel-pan-id-mapping"));
    if (!profile.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    RadioModelPanIdMappingTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "radiomodel_pan_id_mapping_test.moc"
