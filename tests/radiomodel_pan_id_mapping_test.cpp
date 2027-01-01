#include "TestSettingsProfile.h"
#include "core/backends/IRadioBackend.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QEvent>
#include <QSignalSpy>
#include <QString>
#include <QtTest>

#include <array>
#include <cstddef>
#include <thread>
#include <memory>

using namespace AetherSDR;

class RadioModelPanIdMappingTest : public QObject
{
    Q_OBJECT

private slots:
    void flexIdsPassThrough();
    void opaqueIdsRoundTripAndReuseRetiredSlot();
    void removalCannotReserveAnIndex();
    void emptyRemovalCannotCloseTheFirstNamedDisplay();
    void unnamedSlicePanUsesTheFirstDisplay();
    void removalDuringSpectrumDelivery();
    void mappedDisplayNeedsCurrentPanAndDistinctChild();
    void queuedMetadataCannotReachReplacement();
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

    // A remote resource may look like another slot's neutral model ID.
    const std::array backendIds{QStringLiteral("hl2-3"), QStringLiteral("receiver/B"),
                                QStringLiteral("hl2-0"), QStringLiteral("0xe1000000")};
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

void RadioModelPanIdMappingTest::removalCannotReserveAnIndex()
{
    RadioModel model;
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    IRadioBackend& backend = *model.backend();
    const QString first = QStringLiteral("rx-A");
    const QString extra = QStringLiteral("rx-B");
    const QString next = QStringLiteral("rx-C");
    const QString slot = RadioModel::neutralPanIdStringForTest(1);
    backend.panCenterBandwidthChanged(first, 14.0, 0.048);
    backend.panWideChanged(QStringLiteral("not-announced"), true);
    backend.panRemoved(QStringLiteral("never-published"));
    backend.panCenterBandwidthChanged(extra, 7.0, 0.096);
    QCOMPARE(model.backendPanIdForTest(slot), extra);
    backend.panRemoved(extra);
    backend.panRemoved(extra);
    backend.panCenterBandwidthChanged(next, 10.0, 0.048);
    QCOMPARE(model.backendPanIdForTest(slot), next);
    QCOMPARE(model.panadapters().size(), 2);
}

void RadioModelPanIdMappingTest::emptyRemovalCannotCloseTheFirstNamedDisplay()
{
    RadioModel model;
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    IRadioBackend& backend = *model.backend();
    const QString first = RadioModel::neutralPanIdStringForTest(0);
    backend.panCenterBandwidthChanged(QStringLiteral("named"), 14.0, 0.048);
    backend.panRemoved(QString());
    QVERIFY(model.panadapter(first));
    QCOMPARE(model.backendPanIdForTest(first), QStringLiteral("named"));
}

void RadioModelPanIdMappingTest::unnamedSlicePanUsesTheFirstDisplay()
{
    RadioModel model;
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    IRadioBackend& backend = *model.backend();
    backend.panCenterBandwidthChanged(QStringLiteral("named"), 14.0, 0.048);
    SliceDelta delta;
    delta.inUse = true;
    delta.frequency = 14.01;
    delta.panId = QString();
    backend.sliceChanged(0, delta);
    QVERIFY(model.slice(0));
    QCOMPARE(model.slice(0)->panId(), RadioModel::neutralPanIdStringForTest(0));
    // The unnamed report reserved no slot, so the next display is the second one.
    backend.panCenterBandwidthChanged(QStringLiteral("next"), 7.0, 0.048);
    QCOMPARE(model.backendPanIdForTest(RadioModel::neutralPanIdStringForTest(1)), QStringLiteral("next"));
}

void RadioModelPanIdMappingTest::mappedDisplayNeedsCurrentPanAndDistinctChild()
{
    RadioModel model;
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    IRadioBackend& backend = *model.backend();
    const QString key = QStringLiteral("rx-B");
    backend.panCenterBandwidthChanged(QStringLiteral("rx-A"), 7.0, 0.048);
    backend.panCenterBandwidthChanged(key, 14.0, 0.048);
    auto* pan = model.panadapter(RadioModel::neutralPanIdStringForTest(1));
    QVERIFY(pan);
    auto lease = std::make_shared<ReceiveDataEpoch>();
    QSignalSpy spectra(&model, &RadioModel::panFeedSpectrumReady);
    QSignalSpy rows(&model, &RadioModel::panFeedWaterfallRowReady);
    QSignalSpy levels(&model, &RadioModel::panFeedWaterfallAutoBlackLevel);
    ReceiveSpectrumFrame frame;
    frame.mapping = {key, 14000000, 48000, 120, false, false, 1};
    frame.binsDbm = {-109, -65};
    frame.lease = lease;
    backend.receiveSpectrumReady(frame);
    QCOMPARE(spectra.size(), 1);
    QCOMPARE(spectra.first().first().toUInt(), pan->panStreamId());
    QVERIFY(rows.isEmpty());
    ReceiveWaterfallRow row;
    row.lease = lease;
    row.intensity = {1, 2, 3};
    row.mapping = {key, 14000000, 48000, 0, false, true, 2};
    backend.receiveWaterfallReady(row);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().first().toUInt(), pan->wfStreamId());
    QVERIFY(pan->wfStreamId() != pan->panStreamId());
    QVERIFY(levels.isEmpty());
    const auto delivery = rows.first().last().value<PanDelivery>();
    QVERIFY(delivery.black && *delivery.black == 0);
    frame.mapping.id = "unknown";
    backend.receiveSpectrumReady(frame);
    QCOMPARE(model.panadapters().size(), 2);
    row.mapping.centerHz += 1;
    backend.receiveWaterfallReady(row);
    lease->active = false;
    QVERIFY(!delivery.current());
    frame.mapping.id = key;
    backend.receiveSpectrumReady(frame);
    QCOMPARE(spectra.size(), 1);
    QCOMPARE(rows.size(), 1);
}

void RadioModelPanIdMappingTest::removalDuringSpectrumDelivery()
{
    RadioModel model;
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    IRadioBackend& backend = *model.backend();
    const QString id = QStringLiteral("rx-A");
    backend.panCenterBandwidthChanged(id, 14.0, 0.048);
    QSignalSpy rows(&model, &RadioModel::panFeedWaterfallRowReady);
    connect(&model, &RadioModel::panFeedSpectrumReady, &model, [&] {
        backend.panRemoved(id);
        backend.panCenterBandwidthChanged(id, 7.0, 0.096);
    }, Qt::SingleShotConnection);
    const float sample = -96.0f;
    const QByteArray bins(reinterpret_cast<const char*>(&sample), sizeof(sample));
    backend.spectrumFrameReady(0, bins);
    QCOMPARE(rows.size(), 0);
    backend.spectrumFrameReady(0, bins);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.first().at(2).toDouble(), 7.0 - 0.048);

    model.panadapters().first()->setDisplayRates(0, 100);
    connect(&model, &RadioModel::panFeedSpectrumReady, &model, [&] {
        backend.panCenterBandwidthChanged(id, 10.0, 0.048);
    }, Qt::SingleShotConnection);
    backend.spectrumFrameReady(0, bins);
    QCOMPARE(rows.size(), 1);
    backend.spectrumFrameReady(0, bins);
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.last().at(2).toDouble(), 10.0 - 0.024);
}

void RadioModelPanIdMappingTest::queuedMetadataCannotReachReplacement()
{
    RadioModel model;
    const QString id = QStringLiteral("receiver");
    const QString slot = RadioModel::neutralPanIdStringForTest(0);
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    IRadioBackend* old = model.backend();
    old->panCenterBandwidthChanged(id, 14.0, 0.048);
    // Deliver the queued signals only after the replacement reuses both IDs.
    std::thread worker([old, id] {
        emit old->panWideChanged(id, true);
        emit old->panRemoved(id);
    });
    worker.join();
    QVERIFY(model.rebuildBackendForTest(QStringLiteral("hl2")));
    model.backend()->panCenterBandwidthChanged(id, 7.0, 0.048);
    QVERIFY(model.panadapter(slot));
    QVERIFY(!model.panadapter(slot)->wideActive());
    QCoreApplication::sendPostedEvents(&model, QEvent::MetaCall);
    QVERIFY(model.panadapter(slot));
    QVERIFY(!model.panadapter(slot)->wideActive());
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
