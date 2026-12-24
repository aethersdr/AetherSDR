#include "TestSettingsProfile.h"
#include "gui/MainWindow.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/NnrSettings.h"
#include "core/UpdateSettings.h"
#include "core/backends/SliceDelta.h"
#include "core/backends/flex/FlexBackend.h"
#include "models/Nr2SettingsModel.h"
#include "models/RadioModel.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QPushButton>
#include <QTest>
#include <QTimer>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool ok, const QString& what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", qPrintable(what));
    if (!ok) {
        ++failures;
    }
}

bool waitFor(const std::function<bool()>& condition, int timeoutMs = 5000)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!condition()) {
        if (elapsed.elapsed() > timeoutMs) {
            return false;
        }
        QTest::qWait(20);
    }
    return true;
}

constexpr int kPastRestoreDelayMs = 1000;

class NoRadioBackend final : public IRadioBackend {
public:
    RadioCapabilities capabilities() const override { return FlexBackend().capabilities(); }
    bool isConnected() const override { return true; }
    ReceiveControlPolicy receiveControlPolicy() const override { return ReceiveControlPolicy::Confirmed; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

QString activeMethod(const AudioEngine& audio)
{
    if (audio.nr2Enabled()) { return QStringLiteral("NR2"); }
    if (audio.nr4Enabled()) { return QStringLiteral("NR4"); }
    if (audio.mnrEnabled()) { return QStringLiteral("MNR"); }
    if (audio.dfnrEnabled()) { return QStringLiteral("DFNR"); }
    if (audio.rn2Enabled()) { return QStringLiteral("RN2"); }
    if (audio.nnrEnabled()) { return QStringLiteral("NNR"); }
    return {};
}

QString savedMethod()
{
    if (Nr2SettingsModel::instance().config().enabled) {
        return QStringLiteral("NR2");
    }
    for (const char* method : {"Rn2", "Nr4", "Dfnr", "Mnr"}) {
        const QString key = QStringLiteral("Client%1Enabled").arg(QLatin1String(method));
        if (AppSettings::instance().value(key, "False").toString() == QLatin1String("True")) {
            return QString::fromLatin1(method).toUpper();
        }
    }
    return NnrSettings::enabled() ? QStringLiteral("NNR") : QString();
}

void seedLastSession(const QString& method)
{
    AppSettings& settings = AppSettings::instance();
    const auto flag = [&method](const char* name) {
        return method == QLatin1String(name) ? "True" : "False";
    };
    Nr2SettingsModel::instance().setEnabled(method == QLatin1String("NR2"));
    settings.setValue("ClientRn2Enabled", flag("RN2"));
    settings.setValue("ClientNr4Enabled", flag("NR4"));
    settings.setValue("ClientDfnrEnabled", flag("DFNR"));
    settings.setValue("ClientMnrEnabled", flag("MNR"));
    NnrSettings::setEnabled(method == QLatin1String("NNR"));
}

} // namespace

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    TestSettingsProfile profile(QStringLiteral("aether-dsp-selection-persistence"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    AppSettings::instance().setValue("AutoConnectToLastRadio", "False");
    AppSettings::instance().setValue("PcAudioEnabled", "False");
    UpdateSettings::setCheckOnStartup(false);

    MainWindow window;
    auto backend = std::make_unique<NoRadioBackend>();
    NoRadioBackend* radio = backend.get();
    window.radioModel().setBackendForTest(std::move(backend), QStringLiteral("flex"));
    emit window.radioModel().capabilitiesChanged(true, radio->capabilities());
    emit radio->panCenterBandwidthChanged(QStringLiteral("0x40000000"), 14.2, 0.1);
    AudioEngine* audio = window.audioEngine();

    const auto addSlice = [radio] {
        SliceDelta slice;
        slice.panId = QStringLiteral("0x40000000");
        slice.letter = QStringLiteral("A");
        slice.frequency = 14.2;
        slice.mode = QStringLiteral("USB");
        slice.modeList = QStringList{"USB", "LSB", "CW", "DIGU"};
        slice.filterLow = 100;
        slice.filterHigh = 2800;
        slice.audioGain = 50.0f;
        slice.audioMute = false;
        slice.active = true;
        emit radio->sliceChanged(0, slice);
    };
    const auto setMode = [radio](const QString& mode) {
        SliceDelta slice;
        slice.mode = mode;
        emit radio->sliceChanged(0, slice);
    };
    const auto removeSlice = [radio, &window] {
        emit radio->sliceRemoved(0);
        QTest::qWait(50);
        return window.radioModel().slices().isEmpty();
    };
    const auto waitPastRestore = [audio] {
        QEventLoop loop;
        QTimer::singleShot(kPastRestoreDelayMs, &loop, &QEventLoop::quit);
        loop.exec();
        QMetaObject::invokeMethod(audio, [] {}, Qt::BlockingQueuedConnection);
        QCoreApplication::processEvents();
    };
    const auto reloadSlice = [&] {
        const bool gone = removeSlice();
        addSlice();
        waitPastRestore();
        return gone && window.radioModel().slices().size() == 1;
    };
    const auto active = [audio] { return activeMethod(*audio); };
    const auto setNr2 = [audio](bool on) {
        QMetaObject::invokeMethod(audio, [audio, on] { audio->setNr2Enabled(on); },
                                  Qt::BlockingQueuedConnection);
    };
    const auto button = [&window](const QString& method) {
        return window.findChild<QPushButton*>(QStringLiteral("dspMethodBtn") + method);
    };

    const auto settled = [&](const QString& method) {
        if (active() != method) {
            return false;
        }
        for (const char* name : {"NR4", "MNR", "DFNR", "RN2", "NNR"}) {
            if (button(QLatin1String(name))->isChecked() != (method == QLatin1String(name))) {
                return false;
            }
        }
        return true;
    };

    int restored = 0;
    for (const QString& method : {QStringLiteral("DFNR"), QStringLiteral("RN2"),
                                  QStringLiteral("NR4"), QStringLiteral("MNR"),
                                  QStringLiteral("NNR")}) {
        QPushButton* toggle = button(method);
        check(toggle != nullptr, method + QStringLiteral(" has a selector"));
        if (!toggle || !toggle->isEnabled()) {
            std::printf("[SKIP] %s is not in this build\n", qPrintable(method));
            continue;
        }
        removeSlice();
        seedLastSession(method);
        addSlice();
        if (!waitFor([&] { return settled(method); })) {
            check(method != QLatin1String("RN2"), QStringLiteral("RN2 runs in every build"));
            std::printf("[SKIP] %s cannot start here\n", qPrintable(method));
            continue;
        }
        ++restored;
        check(true, method + QStringLiteral(" left on last session comes back on"));

        toggle->click();
        check(waitFor([&] { return settled({}); }),
              method + QStringLiteral(" switches off"));
        check(reloadSlice() && active().isEmpty(),
              method + QStringLiteral(" switched off stays off when the slices come back"));

        if (active() == method) {
            toggle->click();
            waitFor([&] { return settled({}); });
        }
        seedLastSession({});
        toggle->click();
        check(waitFor([&] { return settled(method); })
                  && waitFor([&] { return savedMethod() == method; }),
              method + QStringLiteral(" switched on is saved at once"));
        check(reloadSlice() && active() == method,
              method + QStringLiteral(" switched on stays on when the slices come back"));

        if (method != QLatin1String("RN2")) {
            seedLastSession(method);
            button(QStringLiteral("RN2"))->click();
            check(waitFor([&] { return settled(QStringLiteral("RN2")); }),
                  QStringLiteral("RN2 replaces ") + method);
            check(reloadSlice() && active() == QLatin1String("RN2"),
                  method + QStringLiteral(" replaced by RN2 does not return with the slices"));
        }
    }
    check(restored > 0, QStringLiteral("at least one method was exercised"));

    removeSlice();
    seedLastSession(QStringLiteral("RN2"));
    addSlice();
    check(waitFor([&] { return active() == QLatin1String("RN2"); }),
          QStringLiteral("RN2 is on before CW"));
    setMode(QStringLiteral("CW"));
    check(waitFor([&] { return active().isEmpty(); }),
          QStringLiteral("CW switches RN2 off automatically"));
    QTest::qWait(100);
    check(savedMethod() == QLatin1String("RN2"),
          QStringLiteral("the automatic off is not saved as the operator's choice"));
    setMode(QStringLiteral("USB"));
    check(waitFor([&] { return active() == QLatin1String("RN2"); }),
          QStringLiteral("RN2 returns with voice"));

    waitPastRestore();
    seedLastSession({});
    setNr2(true);
    check(waitFor([&] { return savedMethod() == QLatin1String("NR2"); }),
          QStringLiteral("NR2 switched on is saved at once"));
    seedLastSession(QStringLiteral("NR2"));
    setNr2(false);
    check(waitFor([&] { return savedMethod().isEmpty(); }),
          QStringLiteral("NR2 switched off is saved at once"));

    setNr2(true);
    check(waitFor([&] { return savedMethod() == QLatin1String("NR2"); }),
          QStringLiteral("NR2 is on before compressed audio"));
    AppSettings::instance().setValue("AudioCompression", "Opus");
    emit window.radioModel().connectionStateChanged(true);
    check(waitFor([&] { return active().isEmpty(); }),
          QStringLiteral("compressed audio switches NR2 off automatically"));
    QTest::qWait(100);
    check(savedMethod() == QLatin1String("NR2"),
          QStringLiteral("the compressed-audio off is not saved as the operator's choice"));
    button(QStringLiteral("RN2"))->click();
    check(waitFor([&] { return savedMethod() == QLatin1String("RN2"); }),
          QStringLiteral("a method chosen after it is saved"));

    std::printf(failures == 0 ? "PASSED\n" : "FAILED (%d failures)\n", failures);
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    std::fflush(stdout);
    std::quick_exit(failures == 0 ? 0 : 1);
}
