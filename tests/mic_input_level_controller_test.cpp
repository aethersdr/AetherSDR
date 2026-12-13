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

std::unique_ptr<MicInputLevelController> controllerFor(FakeMic& mic)
{
    return std::make_unique<MicInputLevelController>(
        std::make_unique<OsInputVolume>(std::make_unique<FakeProperties>(&mic)),
        [] { return MicInputLevelController::Device{"uid", QStringLiteral("Test Mic")}; });
}

void quietOver(MicInputLevelController& controller, float peakDbfs)
{
    for (int i = 0; i < 80; ++i) {
        controller.addCaptureBlock(peakDbfs, 50, TxAudioSource::Microphone, true);
    }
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
            [] { return MicInputLevelController::Device{"uid", QStringLiteral("Test Mic")}; });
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
