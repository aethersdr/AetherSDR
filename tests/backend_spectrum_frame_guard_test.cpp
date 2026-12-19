// RadioModel::onBackendSpectrumFrame is where a non-Flex backend's float32
// spectrum enters the app. A frame with a non-finite bin stops there, so no
// consumer sees it: a NaN bin hangs the S-History detector's region scan.
//
// Socket-free: the real simulator backend is built through the production
// family switch and never dialed.

#include "TestSettingsProfile.h"
#include "models/RadioModel.h"

#include <QCoreApplication>
#include <QLoggingCategory>
#include <QSignalSpy>
#include <QTest>

#include <limits>

using namespace AetherSDR;

namespace {

int g_dropLogs = 0;

void countDropLogs(QtMsgType, const QMessageLogContext&, const QString& message)
{
    if (message.contains(QStringLiteral("non-finite bins"))) { ++g_dropLogs; }
}

QByteArray frameOf(const QVector<float>& bins)
{
    return QByteArray(reinterpret_cast<const char*>(bins.constData()),
                      static_cast<qsizetype>(bins.size() * sizeof(float)));
}

} // namespace

class BackendSpectrumFrameGuardTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void dropsFramesWithNonFiniteBins()
    {
        RadioModel model;
        QVERIFY(model.rebuildBackendForTest(QStringLiteral("sim")));
        QSignalSpy frames(&model, &RadioModel::panFeedSpectrumReady);
        QLoggingCategory::setFilterRules(QStringLiteral("aether.protocol.debug=true"));
        g_dropLogs = 0;
        const QtMessageHandler previous = qInstallMessageHandler(countDropLogs);

        QVector<float> bins(64, -120.0f);
        bins[10] = -80.0f;
        emit model.backend()->spectrumFrameReady(0, frameOf(bins));
        QCOMPARE(frames.size(), 1);
        QCOMPARE(frames.takeFirst().at(1).value<QVector<float>>(), bins);

        for (const float bad : {std::numeric_limits<float>::quiet_NaN(),
                                std::numeric_limits<float>::infinity(),
                                -std::numeric_limits<float>::infinity()}) {
            bins[20] = bad;
            emit model.backend()->spectrumFrameReady(0, frameOf(bins));
        }
        QCOMPARE(frames.size(), 0);
        QCOMPARE(g_dropLogs, 1);

        bins[20] = -120.0f;
        emit model.backend()->spectrumFrameReady(0, frameOf(bins));
        QCOMPARE(frames.size(), 1);

        // A new run of bad frames logs again.
        bins[30] = std::numeric_limits<float>::quiet_NaN();
        emit model.backend()->spectrumFrameReady(0, frameOf(bins));
        QCOMPARE(frames.size(), 1);
        QCOMPARE(g_dropLogs, 2);

        qInstallMessageHandler(previous);
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("backend-spectrum-frame-guard"));
    if (!profile.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    BackendSpectrumFrameGuardTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "backend_spectrum_frame_guard_test.moc"
