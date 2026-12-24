#include "TestSettingsProfile.h"
#include "core/OsInputVolume.h"
#include "gui/CanonMessageBox.h"
#include "gui/MicInputLevelController.h"

#include <QApplication>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QtTest>

using namespace AetherSDR;

namespace {

struct FakeMic {
    std::optional<float> scalar{0.2785f};
    std::optional<float> decibels{37.0f};
    bool settable{true};
    bool refuseWrites{false};
    int  writes{0};
};

class FakeProperties final : public InputVolumeProperties {
public:
    explicit FakeProperties(FakeMic* mic) : m_mic(mic) {}
    bool has(const QByteArray& id, Control control, unsigned element) const override
    {
        return get(id, control, element).has_value();
    }
    bool settable(const QByteArray& id, Control control, unsigned element) const override
    {
        return m_mic->settable && has(id, control, element);
    }
    std::optional<float> get(const QByteArray&, Control control, unsigned element) const override
    {
        if (element != 0) {
            return std::nullopt;
        }
        return control == Control::Scalar ? m_mic->scalar : m_mic->decibels;
    }
    bool set(const QByteArray&, Control control, unsigned, float value) override
    {
        ++m_mic->writes;
        if (m_mic->refuseWrites) {
            return false;
        }
        if (control == Control::Decibels) {
            m_mic->decibels = value;
        } else {
            m_mic->scalar = value;
        }
        return true;
    }
    std::optional<std::pair<float, float>> decibelRange(const QByteArray&, unsigned) const override
    {
        return std::pair{18.0f, 54.0f};
    }

private:
    FakeMic* m_mic;
};

const MicInputLevelController::Device kTestMic{"uid", QStringLiteral("Test Mic"), 1};

std::unique_ptr<MicInputLevelController> controllerFor(FakeMic& mic)
{
    return std::make_unique<MicInputLevelController>(
        std::make_unique<OsInputVolume>(std::make_unique<FakeProperties>(&mic)),
        [] { return kTestMic; });
}

void captureMs(MicInputLevelController& controller, float peakDbfs, int ms,
               const MicInputLevelController::Device& device = kTestMic)
{
    for (int elapsed = 0; elapsed < ms; elapsed += 50) {
        controller.addCaptureBlock(peakDbfs, 50, TxAudioSource::Microphone, true, device);
    }
}

void quietOver(MicInputLevelController& controller, float peakDbfs)
{
    captureMs(controller, peakDbfs, 4000);
}

QPushButton* button(CanonMessageBox* box, const char* name)
{
    return box->findChild<QPushButton*>(QString::fromLatin1(name));
}

} // namespace

class MicInputLevelControllerTest : public QObject {
    Q_OBJECT

private slots:
    void noticeOncePerTransmission()
    {
        FakeMic mic;
        const auto controller = controllerFor(mic);
        QSignalSpy quiet(controller.get(), &MicInputLevelController::microphoneQuiet);
        quietOver(*controller, -38.0f);
        QCOMPARE(quiet.count(), 1);
        QCOMPARE(quiet.first().at(0).toString(),
                 QStringLiteral("Your microphone is very quiet: its peak in the first 3 seconds "
                                "of this transmission was -38 dBFS. The system input level of "
                                "Test Mic is 28 % / 37 dB. Raise it here or in the system sound "
                                "settings."));
        QCOMPARE(quiet.first().at(1).toBool(), true);
        quietOver(*controller, -38.0f);
        QCOMPARE(quiet.count(), 1);
        controller->transmitEnded();
        quietOver(*controller, -38.0f);
        QCOMPARE(quiet.count(), 2);
        QCOMPARE(mic.writes, 0);
    }

    void unsupportedPlatformOnlyTells()
    {
        MicInputLevelController controller(
            std::make_unique<OsInputVolume>(nullptr),
            [] { return kTestMic; });
        QSignalSpy quiet(&controller, &MicInputLevelController::microphoneQuiet);
        quietOver(controller, -38.0f);
        QCOMPARE(quiet.count(), 1);
        QCOMPARE(quiet.first().at(0).toString(),
                 QStringLiteral("Your microphone is very quiet: its peak in the first 3 seconds "
                                "of this transmission was -38 dBFS. Raise the input level in the "
                                "system sound settings."));
        QCOMPARE(quiet.first().at(1).toBool(), false);
        QVERIFY(!controller.supported());
        QVERIFY(controller.currentLevelText().isEmpty());
        QVERIFY(!controller.openRaiseDialog(nullptr));
    }

    void readOnlyAndMaximumLevelsOfferNoRaise()
    {
        FakeMic locked;
        locked.settable = false;
        const auto controller = controllerFor(locked);
        QSignalSpy quiet(controller.get(), &MicInputLevelController::microphoneQuiet);
        quietOver(*controller, -38.0f);
        QCOMPARE(quiet.first().at(1).toBool(), false);
        QVERIFY(quiet.first().at(0).toString().endsWith(
            QStringLiteral("Raise the input level in the system sound settings.")));
        QVERIFY(!controller->openRaiseDialog(nullptr));

        FakeMic atMaximum;
        atMaximum.scalar = 1.0f;
        atMaximum.decibels = 54.0f;
        const auto maxed = controllerFor(atMaximum);
        QSignalSpy maxedQuiet(maxed.get(), &MicInputLevelController::microphoneQuiet);
        quietOver(*maxed, -38.0f);
        QCOMPARE(maxedQuiet.first().at(1).toBool(), false);
        QVERIFY(maxedQuiet.first().at(0).toString().endsWith(
            QStringLiteral("That is its maximum: check the microphone itself, or speak closer "
                           "to it.")));
    }

    void cancelAndCloseWriteNothing()
    {
        FakeMic mic;
        const auto controller = controllerFor(mic);
        quietOver(*controller, -38.0f);
        for (const char* how : {"cancel", "close", "default"}) {
            QPointer<CanonMessageBox> box = controller->openRaiseDialog(nullptr);
            QVERIFY(box);
            if (qstrcmp(how, "cancel") == 0) {
                button(box, "micInputLevelRaiseCancel")->click();
            } else if (qstrcmp(how, "close") == 0) {
                box->close();
            } else {
                QTest::keyClick(box, Qt::Key_Return);
            }
            QTRY_VERIFY(!box || !box->isVisible());
            QTRY_VERIFY(!box);
            QCOMPARE(mic.writes, 0);
        }
        QCOMPARE(*mic.decibels, 37.0f);
    }

    void raiseWritesOnceOnAccept()
    {
        FakeMic mic;
        const auto controller = controllerFor(mic);
        quietOver(*controller, -26.0f);
        QSignalSpy finished(controller.get(), &MicInputLevelController::raiseFinished);
        QPointer<CanonMessageBox> box = controller->openRaiseDialog(nullptr);
        QVERIFY(box);
        QCOMPARE(mic.writes, 0);
        QVERIFY(box->accessibleDescription().contains(
            QStringLiteral("The system input level of Test Mic is 28 % / 37 dB. Set it to "
                           "49 dB?")));
        // Accept applies the level now, so the dialog says so: it is usually
        // answered while still keyed.
        QVERIFY(box->accessibleDescription().contains(
            QStringLiteral("It takes effect at once, also during a transmission.")));
        QCOMPARE(controller->openRaiseDialog(nullptr), box.data());
        button(box, "micInputLevelRaiseConfirm")->click();
        QCOMPARE(mic.writes, 1);
        QCOMPARE(*mic.decibels, 49.0f);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toBool(), true);
        QTRY_VERIFY(!box);
    }

    void oneRaiseIsAtMostTwelveDecibels()
    {
        FakeMic mic;
        const auto controller = controllerFor(mic);
        quietOver(*controller, -45.0f);
        QPointer<CanonMessageBox> box = controller->openRaiseDialog(nullptr);
        QVERIFY(box);
        QVERIFY(box->accessibleDescription().contains(
            QStringLiteral("Set it to 49 dB?")));
        button(box, "micInputLevelRaiseConfirm")->click();
        QCOMPARE(*mic.decibels, 49.0f);
        QTRY_VERIFY(!box);

        // Still quiet on the next over: the rest is proposed, up to the maximum.
        controller->transmitEnded();
        quietOver(*controller, -33.0f);
        box = controller->openRaiseDialog(nullptr);
        QVERIFY(box);
        QVERIFY(box->accessibleDescription().contains(
            QStringLiteral("Set it to 54 dB (the maximum)?")));
        button(box, "micInputLevelRaiseConfirm")->click();
        QCOMPARE(*mic.decibels, 54.0f);
        QCOMPARE(mic.writes, 2);
        QTRY_VERIFY(!box);
    }

    void silentOverOffersNoRaise()
    {
        FakeMic mic;
        const auto controller = controllerFor(mic);
        QSignalSpy quiet(controller.get(), &MicInputLevelController::microphoneQuiet);
        quietOver(*controller, -75.0f);
        QCOMPARE(quiet.count(), 1);
        QCOMPARE(quiet.first().at(1).toBool(), false);
        QVERIFY(quiet.first().at(0).toString().endsWith(
            QStringLiteral("Raise the input level in the system sound settings.")));
        QVERIFY(!controller->proposal());
        QVERIFY(!controller->openRaiseDialog(nullptr));
        QCOMPARE(mic.writes, 0);
    }

    void levelChangedBeforeConfirmWritesNothingAndAsksAgain()
    {
        FakeMic mic;
        const auto controller = controllerFor(mic);
        quietOver(*controller, -38.0f);
        QSignalSpy finished(controller.get(), &MicInputLevelController::raiseFinished);
        QPointer<CanonMessageBox> box = controller->openRaiseDialog(nullptr);
        QVERIFY(box);
        QVERIFY(box->accessibleDescription().contains(QStringLiteral("Set it to 49 dB?")));
        mic.decibels = 18.0f;
        button(box, "micInputLevelRaiseConfirm")->click();
        QCOMPARE(mic.writes, 0);
        QCOMPARE(*mic.decibels, 18.0f);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toBool(), false);
        QTRY_VERIFY(!box);
        QPointer<CanonMessageBox> again = controller->openRaiseDialog(nullptr);
        QVERIFY(again);
        QVERIFY(again->accessibleDescription().contains(QStringLiteral("Set it to 30 dB?")));
        button(again, "micInputLevelRaiseConfirm")->click();
        QCOMPARE(mic.writes, 1);
        QCOMPARE(*mic.decibels, 30.0f);
    }

    void deviceReplacedBeforeConfirmWritesNothingAndDoesNotAskAgain()
    {
        FakeMic mic;
        MicInputLevelController::Device current = kTestMic;
        MicInputLevelController controller(
            std::make_unique<OsInputVolume>(std::make_unique<FakeProperties>(&mic)),
            [&current] { return current; });
        quietOver(controller, -38.0f);
        QSignalSpy finished(&controller, &MicInputLevelController::raiseFinished);
        QWidget parent;
        QPointer<CanonMessageBox> box = controller.openRaiseDialog(&parent);
        QVERIFY(box);
        current = {"uid-b", QStringLiteral("Other Mic"), 2};
        button(box, "micInputLevelRaiseConfirm")->click();
        QCOMPARE(mic.writes, 0);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toBool(), false);
        QTRY_VERIFY(!box);
        QCOMPARE(parent.findChildren<CanonMessageBox*>().size(), 0);
        QCOMPARE(finished.first().at(1).toString(),
                 QStringLiteral("Test Mic is no longer the microphone in use, so nothing was "
                                "set."));
    }

    void unreadableLevelAtConfirmWritesNothing()
    {
        FakeMic mic;
        const auto controller = controllerFor(mic);
        quietOver(*controller, -38.0f);
        QSignalSpy finished(controller.get(), &MicInputLevelController::raiseFinished);
        QPointer<CanonMessageBox> box = controller->openRaiseDialog(nullptr);
        QVERIFY(box);
        mic.decibels.reset();
        button(box, "micInputLevelRaiseConfirm")->click();
        QCOMPARE(mic.writes, 0);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toBool(), false);
        QCOMPARE(finished.first().at(1).toString(),
                 QStringLiteral("The input level of Test Mic could not be read, so nothing "
                                "was set."));
    }

    void measurementStaysWithItsDevice()
    {
        FakeMic mic;
        MicInputLevelController::Device current = kTestMic;
        MicInputLevelController controller(
            std::make_unique<OsInputVolume>(std::make_unique<FakeProperties>(&mic)),
            [&current] { return current; });
        QSignalSpy quiet(&controller, &MicInputLevelController::microphoneQuiet);
        QSignalSpy withdrawn(&controller, &MicInputLevelController::noticeWithdrawn);
        const MicInputLevelController::Device other{"uid-b", QStringLiteral("Other Mic"), 2};
        captureMs(controller, -38.0f, 2950);
        current = other;
        captureMs(controller, -80.0f, 50, other);
        QCOMPARE(quiet.count(), 0);

        current = kTestMic;
        captureMs(controller, -38.0f, 4000);
        QCOMPARE(quiet.count(), 1);
        QCOMPARE(quiet.first().at(2).toByteArray(), QByteArray("uid"));
        current = other;
        controller.captureDeviceChanged();
        QCOMPARE(withdrawn.count(), 1);
        QVERIFY(!controller.openRaiseDialog(nullptr, "uid"));
        QCOMPARE(mic.writes, 0);
    }

    void normalOverAfterSilentOneOffersRaiseAgain()
    {
        FakeMic mic;
        const auto controller = controllerFor(mic);
        quietOver(*controller, -75.0f);
        QVERIFY(!controller->proposal());
        controller->transmitEnded();
        QSignalSpy quiet(controller.get(), &MicInputLevelController::microphoneQuiet);
        captureMs(*controller, -10.0f, 4000);
        QCOMPARE(quiet.count(), 0);
        QVERIFY(controller->proposal());
    }

    void refusedWriteIsReported()
    {
        FakeMic mic;
        mic.refuseWrites = true;
        const auto controller = controllerFor(mic);
        quietOver(*controller, -38.0f);
        QSignalSpy finished(controller.get(), &MicInputLevelController::raiseFinished);
        CanonMessageBox* box = controller->openRaiseDialog(nullptr);
        QVERIFY(box);
        button(box, "micInputLevelRaiseConfirm")->click();
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toBool(), false);
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("mic-input-level-controller-test"));
    QApplication app(argc, argv);
    MicInputLevelControllerTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "mic_input_level_controller_test.moc"
