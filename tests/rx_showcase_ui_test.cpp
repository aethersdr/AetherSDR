// The pictures on AetherRX's pages: before and after the noise reduction are
// the same moment, the gate's curve is what the gate does, both move only with
// audio, and the Gate page's controls do what they did in the Classic look.
// No radio, no audio device, isolated settings.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientEq.h"
#include "core/ClientGate.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/SliceDelta.h"
#include "core/dsp/NrTap.h"
#include "core/AetherAgcController.h"
#include "gui/AetherAgcView.h"
#include "gui/AgcKneeView.h"
#include "gui/DiversityView.h"
#include "gui/ClientCompKnob.h"
#include "gui/GateView.h"
#include "gui/NrView.h"
#include "gui/StageControls.h"
#include "gui/StripAgcPanel.h"
#include "gui/StripDiversityPanel.h"
#include "gui/StripGatePanel.h"
#include "models/DiversityModel.h"
#include "models/MeterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QAccessible>
#include <QApplication>
#include <QBuffer>
#include <QLabel>
#include <QDeadlineTimer>
#include <QLineEdit>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QSlider>
#include <QtTest>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

namespace AetherSDR {
class AudioEngineRatesTestAccess {
public:
    static void receive(AudioEngine& engine, const QByteArray& audio)
    {
        engine.processMixedRxAudioData(audio, AudioEngine::RxDspSource::Main, nullptr);
    }
    static bool presents(AudioEngine& engine, const QString& id, const QByteArray& pcm, bool keepAudio)
    {
        auto* source = engine.externalKiwiSource(id, true);
        source->txResumeDeadline = QDeadlineTimer(QDeadlineTimer::Forever);
        source->keepAudioDuringTx = keepAudio;
        engine.processMixedRxAudioData(pcm, AudioEngine::RxDspSource::KiwiSdr, source);
        return engine.m_shownAuxiliary == source->clientEffects.get();
    }
    static void expireOwner(AudioEngine& engine) { engine.m_shownAuxiliaryMs -= 301; }
    static void prepareRate(AudioEngine& engine, int rate) { engine.resetMainPcmState(rate); }
    static void openOutput(AudioEngine& engine) { engine.m_lineOutCaptureEnabled = true; }
    static void setOutput(AudioEngine& engine, QIODevice* device)
    {
        engine.m_rxTimer->stop();
        engine.m_audioDevice = device;
        engine.setRxDeviceRate(24000);
    }
    static QByteArray takeOutput(AudioEngine& engine) { return std::exchange(engine.m_rxOutputBuffer, {}); }
};
}  // namespace AetherSDR

using namespace AetherSDR;

namespace {

constexpr int kRate = 24000;
constexpr int kBlock = 240;

std::vector<float> sine(double hz, float peak, int frames, int from = 0)
{
    std::vector<float> audio(static_cast<std::size_t>(frames) * 2);
    for (int i = 0; i < frames; ++i) {
        const auto at = static_cast<std::size_t>(i) * 2;
        audio[at] = audio[at + 1] = peak * static_cast<float>(
            std::sin(2.0 * std::numbers::pi * hz * (i + from) / kRate));
    }
    return audio;
}

bool switchOn(AudioEngine& audio, NrMethod method)
{
    switch (method) {
    case NrMethod::None: return true;
    case NrMethod::Mnr: audio.setMnrEnabled(true); return audio.mnrEnabled();
    case NrMethod::Nr2: audio.setNr2Enabled(true); return audio.nr2Enabled();
    case NrMethod::Nr4: audio.setNr4Enabled(true); return audio.nr4Enabled();
    case NrMethod::Rn2: audio.setRn2Enabled(true); return audio.rn2Enabled();
    case NrMethod::Dfnr: audio.setDfnrEnabled(true); return audio.dfnrEnabled();
    case NrMethod::Nnr: audio.setNnrEnabled(true); return audio.nnrEnabled();
    default: return false;
    }
}

// Feeds `ms` of audio around a method that takes `gain` off, as the engine does.
struct Feeder {
    NrTap tap;
    int at{0};
    std::int64_t ms{1000};
    void play(int lengthMs, NrMethod method, double hz, float peak, float gain)
    {
        for (int i = 0; i < lengthMs / 10; ++i) {
            const auto before = sine(hz, peak, kBlock, at);
            const auto after = sine(hz, peak * gain, kBlock, at);
            tap.feed(this, method, kRate, 0, before.data(), kBlock, after.data(), kBlock, ms);
            at += kBlock;
            ms += 10;
            QTest::qWait(8);  // in real time: the readings are of the last seconds
        }
        QTest::qWait(50);
    }
};

struct Shown {
    Feeder feed;
    NrView view;
    Shown()
    {
        view.setMotionPreference(Qt::MotionPreference::NoPreference);
        view.setTap(&feed.tap);
        view.setFilterEdges(100, 2900);
        view.resize(480, 200);
        view.show();
        if (!QTest::qWaitForWindowExposed(&view)) {
            qFatal("no window");
        }
    }
};

struct Gate {
    AudioEngine audio;
    ClientGate& dsp{*audio.clientGateRx()};
    StripGatePanel page{&audio, nullptr, StageLook::Light};
    GateView* view{nullptr};
    Gate()
    {
        dsp.prepare(kRate);
        dsp.setMode(ClientGate::Mode::Expander);
        dsp.setThresholdDb(-40.0f);
        dsp.setReturnDb(2.0f);
        dsp.setEnabled(true);
        page.resize(500, 400);
        page.showForRx();
        view = page.findChild<GateView*>();
        view->setMotionPreference(Qt::MotionPreference::NoPreference);
        page.syncControlsFromEngine();
        if (!QTest::qWaitForWindowExposed(&page)) {
            qFatal("no window");
        }
    }
    void play(int ms, float peak)
    {
        auto audio = sine(700.0, peak, kBlock);
        for (int i = 0; i < ms / 10; ++i) {
            auto block = audio;
            dsp.process(block.data(), kBlock, 2);
            QTest::qWait(5);
        }
    }
};

std::vector<float> settingsOf(const ClientGate& g)
{
    return {g.thresholdDb(), g.returnDb(), g.ratio(), g.holdMs(), g.releaseMs(), g.floorDb(),
            g.lookaheadMs()};
}

ClientCompKnob* knobNamed(const QWidget& page, const QString& name)
{
    for (auto* knob : page.findChildren<ClientCompKnob*>()) {
        const auto* a = QAccessible::queryAccessibleInterface(knob);
        if (a && a->text(QAccessible::Name) == name) {
            return knob;
        }
    }
    return nullptr;
}

// A radio without a socket: it takes every AGC setting at once.
class QuietRadio final : public IRadioBackend {
public:
    RadioCapabilities caps;
    QuietRadio() { caps.hasAgcThreshold = true; caps.clientAgc = RadioCapabilities::ClientAgc{}; }
    RadioCapabilities capabilities() const override { return caps; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    bool isConnected() const override { return true; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
    void report(int id, bool mute)
    {
        SliceDelta delta;
        delta.panId = QStringLiteral("receiver");
        delta.frequency = 7.2;
        delta.mode = QStringLiteral("LSB");
        delta.agcMode = QStringLiteral("med");
        delta.agcThreshold = 65;
        delta.audioGain = 50.0;
        delta.audioMute = mute;
        delta.inUse = true;
        emit sliceChanged(id, delta);
    }
};

// Noise that bends at `knee`, silent below -72 dB.
float noiseDb(double agcT, double knee)
{
    return static_cast<float>(
        std::max(-72.0, -38.0 - 13.0 * std::log10(1.0 + std::pow(10.0, (knee - agcT) / 8.0))));
}

struct Agc {
    AudioEngine audio;
    RadioModel radio;
    QuietRadio* backend{nullptr};
    StripAgcPanel page{&audio};
    std::function<float(int)> heardDb{[](int agcT) { return noiseDb(agcT, 54.0); }};
    std::function<float()> sMeter{[] { return -110.0f; }};
    QTimer sound;
    Agc()
    {
        auto owned = std::make_unique<QuietRadio>();
        backend = owned.get();
        radio.setBackendForTest(std::move(owned), QStringLiteral("quiet"));
        backend->report(0, false);
        page.setRadio(&radio);
        page.setSlice(radio.slice(0));
        page.calibratorForTest().setSettleMs(12);
        QObject::connect(&sound, &QTimer::timeout, &page, [this] {
            if (!slice() || !heardDb) return;
            const float rms = std::pow(10.0f, heardDb(slice()->agcThreshold()) / 20.0f);
            for (int i = 0; i < 5; ++i) page.calibratorForTest().onAudioLevel(rms);
            emit radio.meterModel().sLevelChanged(0, sMeter());
        });
        sound.start(1);
        page.show();
        if (!QTest::qWaitForWindowExposed(&page)) qFatal("no window");
        page.refresh();
    }
    SliceModel* slice() { return radio.slice(0); }
    QPushButton* find() { return page.findChild<QPushButton*>(QStringLiteral("aetherAgcFindKnee")); }
    QString title() { return page.findChild<QLabel*>(QStringLiteral("aetherAgcStatus"))->text(); }
    QString detail() { return page.findChild<QLabel*>(QStringLiteral("aetherAgcDetail"))->text(); }
    AgcKneeView* view() { return page.findChild<AgcKneeView*>(); }
    bool sweep()
    {
        find()->click();
        return page.isSweeping() && QTest::qWaitFor([this] { return !page.isSweeping(); }, 5000);
    }
    // Clicks, and waits until the sweep has moved AGC-T well away.
    bool underWay()
    {
        find()->click();
        return QTest::qWaitFor([this] { return slice()->agcThreshold() <= 80
                                            && page.calibratorForTest().curve().size() > 3; }, 5000)
            && page.isSweeping();
    }
};

}  // namespace

class RxShowcaseUiTest : public QObject {
    Q_OBJECT

private slots:
    void beforeAndAfterAreTheSameMoment_data();
    void beforeAndAfterAreTheSameMoment();
    void watchingChangesNoSample_data();
    void watchingChangesNoSample();
    void aSecondStreamWaitsItsTurn();
    void nothingIsKeptWhileNobodyWatches();
    void bothSpectraAreMeasured();
    void theNumberIsTheNoiseTakenAway();
    void offShowsTheAudioAlone();
    void theGatesCurveIsTheGates_data();
    void theGatesCurveIsTheGates();
    void theGateSaysWhatItDoes();
    void theThresholdCanBeDragged();
    void theGatesControlsAreTheSame();
    void findKneeSetsAgcT_data();
    void findKneeSetsAgcT();
    void theKneeStays();
    void withoutAKneeAgcTGoesBack_data();
    void withoutAKneeAgcTGoesBack();
    void anInterruptedSweepPutsAgcTBack_data();
    void anInterruptedSweepPutsAgcTBack();
    void aMovedAgcTStands();
    void findKneeSaysWhyNot_data();
    void findKneeSaysWhyNot();
    void theSpeedsAreTheRadios();
    void aetherAgcTakesThePage();
    void aetherAgcSaysWhyNot();
    void aetherAgcsPictureIsWhatItDid();
    void diversityPageSaysWhatIsMissing();
    void diversityPictureShowsWhatWasMeasured();
};

void RxShowcaseUiTest::beforeAndAfterAreTheSameMoment_data()
{
    QTest::addColumn<int>("method");
    QTest::addColumn<int>("rate");
    for (int rate : {24000, 48000}) {
        const auto add = [rate](const char* name, NrMethod method) {
            QTest::addRow("%s-%d", name, rate) << static_cast<int>(method) << rate;
        };
        add("NR2", NrMethod::Nr2);
        add("NR4", NrMethod::Nr4);
        add("RN2", NrMethod::Rn2);
        add("DFNR", NrMethod::Dfnr);
        add("NNR", NrMethod::Nnr);
#ifdef Q_OS_MACOS
        add("MNR", NrMethod::Mnr);
#endif
    }
}

// The real filters: a voice in noise goes in, and its waveform must stand at
// the same place on both sides.
void RxShowcaseUiTest::beforeAndAfterAreTheSameMoment()
{
    QFETCH(int, method);
    QFETCH(int, rate);
    const int blockFrames = rate / 100;
    AudioEngine audio;
    AudioEngineRatesTestAccess::prepareRate(audio, rate);
    AudioEngineRatesTestAccess::openOutput(audio);
    if (!switchOn(audio, static_cast<NrMethod>(method))) {
        QSKIP("this build cannot run it");
    }
    audio.nrTap().watch();
    QRandomGenerator random(7);
    constexpr int kReach = 960;  // 40 ms at 24 kHz, 20 ms at 48 kHz
    std::vector<double> alike(2 * kReach + 1);
    int pictures = 0;
    std::uint32_t seen = 0;
    auto live = std::make_unique<NrLive>();
    double phase = 0.0;
    for (int block = 0; block < 700; ++block) {
        QByteArray bytes(blockFrames * 2 * static_cast<int>(sizeof(float)), 0);
        auto* out = reinterpret_cast<float*>(bytes.data());
        for (int i = 0; i < blockFrames; ++i) {
            const double t = (block * blockFrames + i) / static_cast<double>(rate);
            const double syllable = std::pow(std::max(0.0, std::sin(2.0 * std::numbers::pi * 2.7 * t)), 0.6);
            phase += 2.0 * std::numbers::pi * (125.0 + 20.0 * std::sin(4.4 * t)) / rate;
            double voice = 0.0;
            for (int h = 2; h < 20; ++h) {
                voice += std::exp(-std::pow((h * 125.0 - 600.0) / 400.0, 2.0)) * std::sin(h * phase + h * h);
            }
            out[2 * i] = out[2 * i + 1] = static_cast<float>(
                0.05 * syllable * voice + 0.004 * (random.generateDouble() - 0.5));
        }
        AudioEngineRatesTestAccess::receive(audio, bytes);
        if (block > 250 && audio.nrTap().read(*live) && live->blocks != seen) {
            seen = live->blocks;
            QCOMPARE(static_cast<int>(live->method), method);
            QCOMPARE(static_cast<int>(live->rate), rate);
            ++pictures;
            for (int lag = -kReach; lag <= kReach; ++lag) {
                for (int i = kReach; i < NrLive::kSamples - kReach; ++i) {
                    alike[static_cast<std::size_t>(lag + kReach)] +=
                        static_cast<double>(live->before[static_cast<std::size_t>(i)])
                        * static_cast<double>(live->after[static_cast<std::size_t>(i + lag)]);
                }
            }
        }
    }
    audio.nrTap().unwatch();
    QVERIFY(pictures > 50);
    const auto best = std::max_element(alike.begin(), alike.end()) - alike.begin() - kReach;
    if (method == static_cast<int>(NrMethod::Mnr)) {
        QCOMPARE(best, 0);
    }
    QVERIFY2(std::abs(best) * 1000 / rate <= 15,
             qPrintable(QStringLiteral("%1 ms apart").arg(best * 1000 / rate)));
}

void RxShowcaseUiTest::watchingChangesNoSample_data()
{
    QTest::addColumn<int>("method");
    QTest::newRow("no method") << static_cast<int>(NrMethod::None);
    QTest::newRow("NR2") << static_cast<int>(NrMethod::Nr2);
    QTest::newRow("RN2") << static_cast<int>(NrMethod::Rn2);
}

// The same audio through the whole receive path, with and without a watcher.
void RxShowcaseUiTest::watchingChangesNoSample()
{
    QFETCH(int, method);
    bool runs = true;
    const auto heard = [&](bool watched) {
        QBuffer device;
        device.open(QIODevice::ReadWrite);
        AudioEngine audio;
        AudioEngineRatesTestAccess::setOutput(audio, &device);
        runs = runs && switchOn(audio, static_cast<NrMethod>(method));
        if (watched) {
            audio.nrTap().watch();
        }
        QRandomGenerator random(7);
        QByteArray all;
        for (int block = 0; block < 200; ++block) {
            std::vector<float> in = sine(700.0, 0.1f, kBlock, block * kBlock);
            for (float& sample : in) {
                sample += static_cast<float>(0.02 * (random.generateDouble() - 0.5));
            }
            AudioEngineRatesTestAccess::receive(audio, QByteArray(reinterpret_cast<const char*>(in.data()),
                static_cast<qsizetype>(in.size() * sizeof(float))));
            all += AudioEngineRatesTestAccess::takeOutput(audio);
        }
        if (watched) {
            auto live = std::make_unique<NrLive>();
            runs = runs && audio.nrTap().read(*live) && live->blocks > 0 && static_cast<int>(live->method) == method;
            audio.nrTap().unwatch();
        }
        AudioEngineRatesTestAccess::setOutput(audio, nullptr);
        return all;
    };
    const QByteArray alone = heard(false);
    const QByteArray watched = heard(true);
    QVERIFY(runs);
    QVERIFY(alone.size() > kRate * static_cast<int>(sizeof(float)));
    QVERIFY(alone != QByteArray(alone.size(), 0));
    QVERIFY(alone == watched);
}

void RxShowcaseUiTest::aSecondStreamWaitsItsTurn()
{
    NrTap tap;
    tap.watch();
    const auto loud = sine(500.0, 0.5f, kBlock * 4);
    const auto quiet = sine(500.0, 0.1f, kBlock * 4);
    const int main = 0;
    const int other = 0;
    NrLive live;
    tap.feed(&main, NrMethod::Nr2, kRate, 0, loud.data(), kBlock * 4, loud.data(), kBlock * 4, 1000);
    QVERIFY(tap.read(live));
    const auto first = live.blocks;
    tap.feed(&other, NrMethod::None, kRate, 0, quiet.data(), kBlock * 4, quiet.data(), kBlock * 4, 1010);
    QVERIFY(tap.read(live));
    QCOMPARE(live.blocks, first);
    QCOMPARE(live.method, NrMethod::Nr2);
    // The first has ended.
    tap.feed(&other, NrMethod::None, kRate, 0, quiet.data(), kBlock * 4, quiet.data(), kBlock * 4, 1400);
    QVERIFY(tap.read(live));
    QCOMPARE(live.method, NrMethod::None);
    QVERIFY(*std::max_element(live.before.begin(), live.before.end()) < 0.11f);

    // The engine chooses the source for the other stage pictures separately.
    // A muted receiver cannot take the display from one that is still audible.
    using Access = AudioEngineRatesTestAccess;
    AudioEngine audio;
    Access::openOutput(audio);
    const QByteArray pcm(reinterpret_cast<const char*>(loud.data()), kBlock * 2 * sizeof(float));
    const QString a = QStringLiteral("first");
    const QString b = QStringLiteral("second");
    QVERIFY(!Access::presents(audio, a, pcm, false));
    QVERIFY(Access::presents(audio, b, pcm, true));
    QVERIFY(!Access::presents(audio, a, pcm, true));
    Access::expireOwner(audio);
    QVERIFY(Access::presents(audio, a, pcm, true));
}

void RxShowcaseUiTest::nothingIsKeptWhileNobodyWatches()
{
    Shown s;
    QVERIFY(s.feed.tap.isWatched());
    s.view.hide();
    QVERIFY(!s.feed.tap.isWatched());
    s.view.show();
    QVERIFY(s.feed.tap.isWatched());

    using Access = AudioEngineRatesTestAccess;
    AudioEngine audio;
    Access::openOutput(audio);
    audio.clientEqRx()->setActiveBandCount(1);
    audio.clientEqRx()->setBand(0, {180.0f, 0.0f, 0.8f, ClientEq::FilterType::HighPass, true, 24});
    audio.clientEqRx()->setEnabled(true);
    const QByteArray pcm(kBlock * 2 * sizeof(float), 0);
    const QString source = QStringLiteral("receiver");
    EqLive picture;
    QVERIFY(Access::presents(audio, source, pcm, true));
    QVERIFY(!audio.clientEqRx()->readLive(picture));
    audio.watchRxPictures();
    QVERIFY(Access::presents(audio, source, pcm, true));
    QVERIFY(audio.clientEqRx()->readLive(picture));
    const auto frames = picture.frames;
    QVERIFY(frames > 0);
    audio.unwatchRxPictures();
    QVERIFY(Access::presents(audio, source, pcm, true));
    QVERIFY(audio.clientEqRx()->readLive(picture));
    QCOMPARE(picture.frames, frames);
}

void RxShowcaseUiTest::bothSpectraAreMeasured()
{
    Shown s;
    s.view.setRunning(true);
    s.feed.play(800, NrMethod::Nr2, 1000.0, 0.1f, 0.1f);
    const float before = s.view.beforeDb(1000.0f);
    const float after = s.view.afterDb(1000.0f);
    QVERIFY2(std::abs(before - after - 20.0f) < 1.0f,
             qPrintable(QStringLiteral("%1 %2").arg(before).arg(after)));
    QVERIFY(s.view.beforeDb(3000.0f) < before - 30.0f);
}

void RxShowcaseUiTest::theNumberIsTheNoiseTakenAway()
{
    Shown s;
    s.view.setRunning(true);
    s.feed.play(1500, NrMethod::Nr2, 700.0, 0.02f, 0.25f);  // 12 dB
    QVERIFY2(std::abs(s.view.lessNoiseDb() - 12.0f) < 1.0f,
             qPrintable(QString::number(s.view.lessNoiseDb())));
    QCOMPARE(s.view.spokenState(), QStringLiteral("NR2. 12 dB less noise"));
}

void RxShowcaseUiTest::offShowsTheAudioAlone()
{
    Shown s;
    s.feed.play(500, NrMethod::None, 1000.0, 0.1f, 1.0f);
    QVERIFY(s.view.beforeDb(1000.0f) > s.view.beforeDb(3000.0f) + 30.0f);
    QVERIFY(s.view.lessNoiseDb() < 0.0f);
    QVERIFY2(!s.view.spokenState().contains(QStringLiteral("less noise")),
             qPrintable(s.view.spokenState()));
}

void RxShowcaseUiTest::theGatesCurveIsTheGates_data()
{
    QTest::addColumn<bool>("hard");
    QTest::addColumn<float>("in");
    for (const float in : {-70.0f, -55.0f, -46.0f, -30.0f}) {
        QTest::addRow("gate %.0f", static_cast<double>(in)) << true << in;
        QTest::addRow("expander %.0f", static_cast<double>(in)) << false << in;
    }
}

void RxShowcaseUiTest::theGatesCurveIsTheGates()
{
    QFETCH(bool, hard);
    QFETCH(float, in);
    Gate g;
    g.dsp.setMode(hard ? ClientGate::Mode::Gate : ClientGate::Mode::Expander);
    g.dsp.setHoldMs(0.0f);
    g.view->syncSettings();
    for (int i = 0; i < 300; ++i) {  // three seconds: settled
        auto audio = sine(1000.0, std::pow(10.0f, in / 20.0f), kBlock);
        g.dsp.process(audio.data(), kBlock, 2);
    }
    // The detector lets go a little between two crests of the tone.
    QVERIFY2(std::abs(g.dsp.outputPeakDb() - g.view->passedDb(in)) < 1.5f,
             qPrintable(QStringLiteral("%1 %2").arg(g.dsp.outputPeakDb()).arg(g.view->passedDb(in))));
}

void RxShowcaseUiTest::theGateSaysWhatItDoes()
{
    Gate g;
    g.play(300, 0.1f);
    QCOMPARE(g.view->spokenState(), QStringLiteral("Open"));
    g.play(1500, 0.002f);
    QVERIFY2(g.view->spokenState().startsWith(QStringLiteral("Closed, holding back 1")),
             qPrintable(g.view->spokenState()));
    g.dsp.setEnabled(false);
    g.page.syncControlsFromEngine();
    QCOMPARE(g.view->spokenState(), QStringLiteral("Gate off"));
}

void RxShowcaseUiTest::theThresholdCanBeDragged()
{
    Gate g;
    const int top = GateView::kTopInset;
    const double field = g.view->height() - top - 18.0;
    const auto y = [&](double db) { return qRound(top - db / 80.0 * field); };
    QTest::mousePress(g.view, Qt::LeftButton, {}, {40, y(-40.0)});
    QTest::mouseMove(g.view, {40, y(-20.0)});
    QTest::mouseRelease(g.view, Qt::LeftButton, {}, {40, y(-20.0)});
    QVERIFY2(std::abs(g.dsp.thresholdDb() + 20.0f) < 1.0f,
             qPrintable(QString::number(g.dsp.thresholdDb())));
}

void RxShowcaseUiTest::theGatesControlsAreTheSame()
{
    AudioEngine before;
    AudioEngine now;
    StripGatePanel classic(&before);
    StripGatePanel light(&now, nullptr, StageLook::Light);
    classic.showForRx();
    light.showForRx();
    QVERIFY(!classic.findChild<StageView*>());
    for (const char* name : {"Thresh", "Return", "Ratio", "Hold", "Release", "Floor"}) {
        for (StripGatePanel* page : {&classic, &light}) {
            ClientCompKnob* knob = knobNamed(*page, QLatin1String(name));
            QVERIFY2(knob, name);
            QTest::keyClick(knob, Qt::Key_Up);
            QTest::keyClick(knob, Qt::Key_PageUp);
        }
    }
    for (StripGatePanel* page : {&classic, &light}) {
        for (auto* slider : page->findChildren<QSlider*>()) {
            QTest::keyClick(slider, Qt::Key_PageUp);
        }
    }
    QCOMPARE(settingsOf(*now.clientGateRx()), settingsOf(*before.clientGateRx()));
    ClientGate untouched;
    QVERIFY(settingsOf(*now.clientGateRx()) != settingsOf(untouched));
}

// ── The radio's AGC ─────────────────────────────────────────────────────

void RxShowcaseUiTest::findKneeSetsAgcT_data()
{
    QTest::addColumn<double>("bend");
    QTest::newRow("low") << 35.0;
    QTest::newRow("middle") << 54.0;
    // Far more of this curve is silent than flat: the lower bend is the
    // sharper one, and it is not the knee.
    QTest::newRow("high") << 82.0;
}

void RxShowcaseUiTest::findKneeSetsAgcT()
{
    QFETCH(double, bend);
    Agc agc;
    agc.heardDb = [bend](int agcT) { return noiseDb(agcT, bend); };
    QVERIFY(agc.sweep());
    const int knee = agc.slice()->agcThreshold();
    QVERIFY2(std::abs(knee - bend) <= 8.0, qPrintable(QString::number(knee)));
    QCOMPARE(agc.view()->knee(), knee);
    QCOMPARE(agc.view()->curve().size(), 26);
    QVERIFY(agc.title().contains(QString::number(knee)));
    QVERIFY(agc.detail().contains(QStringLiteral("It was 65")));
}

void RxShowcaseUiTest::theKneeStays()
{
    Agc agc;
    QVERIFY(agc.sweep());
    const int knee = agc.slice()->agcThreshold();
    QVERIFY(knee != 65);
    agc.page.stopSweep(QStringLiteral("late"));
    agc.page.hide();
    agc.page.show();
    agc.page.setSlice(nullptr);
    QCOMPARE(agc.radio.slice(0)->agcThreshold(), knee);
    agc.page.setSlice(agc.slice());
    QCOMPARE(agc.view()->knee(), -1);  // of another slice, for all it knows
    // A knob moved after the sweep is the operator's.
    agc.slice()->setAgcThreshold(40);
    QTest::qWait(400);
    QCOMPARE(agc.slice()->agcThreshold(), 40);
}

void RxShowcaseUiTest::withoutAKneeAgcTGoesBack_data()
{
    QTest::addColumn<int>("what");
    QTest::addColumn<QString>("title");
    QTest::newRow("nothing changes") << 0 << QStringLiteral("No knee found");
    QTest::newRow("a straight line") << 1 << QStringLiteral("No knee found");
    QTest::newRow("no audio") << 2 << QStringLiteral("No audio to measure");
    QTest::newRow("a voice") << 3 << QStringLiteral("A signal came up");
}

void RxShowcaseUiTest::withoutAKneeAgcTGoesBack()
{
    QFETCH(int, what);
    QFETCH(QString, title);
    Agc agc;
    int count = 0;
    if (what == 0) agc.heardDb = [](int) { return -40.0f; };
    if (what == 1) agc.heardDb = [](int agcT) { return -72.0f + 0.3f * agcT; };
    if (what == 2) agc.heardDb = {};
    if (what == 3) agc.sMeter = [&count] { return (++count / 7) % 2 ? -75.0f : -108.0f; };
    QVERIFY(agc.sweep());
    QCOMPARE(agc.slice()->agcThreshold(), 65);
    QCOMPARE(agc.view()->knee(), -1);
    QCOMPARE(agc.title(), title);
    QVERIFY(agc.detail().contains(QStringLiteral("65")));
}

void RxShowcaseUiTest::anInterruptedSweepPutsAgcTBack_data()
{
    QTest::addColumn<int>("what");
    QTest::newRow("Stop") << 0;
    QTest::newRow("retuned") << 1;
    QTest::newRow("another slice comes on") << 2;
    QTest::newRow("squelch") << 3;
    QTest::newRow("AGC off from elsewhere") << 4;
    QTest::newRow("another slice is picked") << 5;
}

void RxShowcaseUiTest::anInterruptedSweepPutsAgcTBack()
{
    QFETCH(int, what);
    Agc agc;
    SliceModel* slice = agc.slice();
    const int offLevel = slice->agcOffLevel();
    QVERIFY(agc.underWay());
    switch (what) {
    case 0: agc.find()->click(); break;
    case 1: slice->setFrequency(7.21); break;
    case 2: agc.backend->report(1, false); break;
    case 3: slice->setSquelch(true, 20); break;
    case 4: slice->setAgcMode(QStringLiteral("off")); break;
    case 5: agc.page.setSlice(nullptr); break;
    }
    QTRY_VERIFY_WITH_TIMEOUT(!agc.page.isSweeping(), 1000);
    QCOMPARE(slice->agcThreshold(), 65);
    QCOMPARE(slice->agcOffLevel(), offLevel);
    QTest::qWait(60);
    QCOMPARE(slice->agcThreshold(), 65);
}

void RxShowcaseUiTest::aMovedAgcTStands()
{
    Agc agc;
    QVERIFY(agc.underWay());
    agc.slice()->setAgcThreshold(33);  // a controller, or another window
    QVERIFY(!agc.page.isSweeping());
    QCOMPARE(agc.slice()->agcThreshold(), 33);

    QVERIFY(agc.underWay());
    ClientCompKnob* knob = knobNamed(agc.page, QStringLiteral("AGC-T"));
    QVERIFY(knob);
    QTest::keyClick(knob, Qt::Key_Up);
    QVERIFY(!agc.page.isSweeping());
    const int set = agc.slice()->agcThreshold();
    QCOMPARE(qRound(knob->value()), set);
    QTest::qWait(60);
    QCOMPARE(agc.slice()->agcThreshold(), set);
}

void RxShowcaseUiTest::findKneeSaysWhyNot_data()
{
    QTest::addColumn<int>("what");
    QTest::newRow("no slice") << 0;
    QTest::newRow("AGC off") << 1;
    QTest::newRow("muted") << 2;
    QTest::newRow("another slice is heard") << 3;
    QTest::newRow("noise reduction") << 4;
    QTest::newRow("no AGC-T") << 5;
}

void RxShowcaseUiTest::findKneeSaysWhyNot()
{
    QFETCH(int, what);
    Agc agc;
    QVERIFY(agc.find()->isEnabled());
    switch (what) {
    case 0: agc.page.setSlice(nullptr); break;
    case 1: agc.slice()->setAgcMode(QStringLiteral("off")); break;
    case 2: agc.slice()->setAudioMute(true); break;
    case 3: agc.backend->report(1, false); break;
    case 4: agc.slice()->setNr(true); break;
    case 5: agc.backend->caps.hasAgcThreshold = false; break;
    }
    QTRY_VERIFY_WITH_TIMEOUT(!agc.find()->isEnabled(), 1000);
    const QString reason = agc.page.reasonNotToSweep();
    QVERIFY(!reason.isEmpty());
    QCOMPARE(agc.detail(), reason);
    QCOMPARE(agc.find()->accessibleDescription(), reason);
    if (what == 3) {
        agc.backend->report(1, true);
        QTRY_VERIFY_WITH_TIMEOUT(agc.find()->isEnabled(), 1000);
    }
}

void RxShowcaseUiTest::theSpeedsAreTheRadios()
{
    Agc agc;
    const auto button = [&](const char* mode) {
        return agc.page.findChild<QPushButton*>(QStringLiteral("aetherAgcSpeed_")
                                                + QLatin1String(mode));
    };
    QVERIFY(button("med")->isChecked());
    button("fast")->click();
    QCOMPARE(agc.slice()->agcMode(), QStringLiteral("fast"));
    QVERIFY(button("fast")->isChecked() && !button("med")->isChecked());
    agc.slice()->setAgcMode(QStringLiteral("slow"));
    QVERIFY(button("slow")->isChecked());
    agc.backend->caps.agcModes = {QStringLiteral("slow"), QStringLiteral("fast")};
    QTRY_VERIFY(!button("off")->isEnabled());
    QVERIFY(button("fast")->isEnabled());
}

// ── AetherAGC ───────────────────────────────────────────────────────────

namespace {
struct OwnAgc : Agc {
    AetherAgcController controller{&audio, &radio};
    OwnAgc()
    {
        controller.setSliceSource([this] { return slice(); });
        page.setController(&controller);
    }
    ~OwnAgc() { page.setController(nullptr); }
    template <typename T> T* named(const char* name)
    { return page.findChild<T*>(QString::fromLatin1(name)); }
};
}  // namespace

void RxShowcaseUiTest::aetherAgcTakesThePage()
{
    OwnAgc agc;
    auto* aether = agc.named<QPushButton>("aetherAgcUseAether");
    auto* radio = agc.named<QPushButton>("aetherAgcUseRadio");
    auto* automatic = agc.named<QPushButton>("aetherAgcAuto");
    auto* threshold = agc.named<ClientCompKnob>("aetherAgcOwnThreshold");
    QVERIFY(radio->isChecked() && !aether->isChecked() && aether->isEnabled());
    QVERIFY(agc.find()->isVisible() && !automatic->isVisible() && !threshold->isVisible());

    aether->click();
    QCOMPARE(agc.slice()->agcMode(), QStringLiteral("off"));
    QVERIFY(aether->isChecked() && !radio->isChecked());
    QVERIFY(!agc.find()->isVisible() && automatic->isVisible() && threshold->isVisible());
    QVERIFY(!agc.named<QPushButton>("aetherAgcSpeed_off")->isVisible());
    QVERIFY(agc.named<QWidget>("aetherAgcLevelPicture")->isVisible());

    agc.named<QPushButton>("aetherAgcOwnSpeed_fast")->click();
    QCOMPARE(agc.controller.speed(), QStringLiteral("fast"));
    QCOMPARE(agc.slice()->agcMode(), QStringLiteral("off"));  // not the radio's

    automatic->click();
    QVERIFY(agc.controller.isAuto() && automatic->isChecked());
    emit threshold->valueChanged(-75.0f);
    QVERIFY(!agc.controller.isAuto() && !automatic->isChecked());
    QCOMPARE(agc.controller.thresholdDb(), -75.0);

    radio->click();
    QCOMPARE(agc.slice()->agcMode(), QStringLiteral("med"));
    QVERIFY(agc.find()->isVisible() && radio->isChecked());
}

void RxShowcaseUiTest::diversityPageSaysWhatIsMissing()
{
    RadioModel radio;
    auto owned = std::make_unique<QuietRadio>();
    QuietRadio* backend = owned.get();
    backend->caps.diversityControl.emplace();
    radio.setBackendForTest(std::move(owned), QStringLiteral("quiet"));
    SliceDelta delta;
    delta.panId = QStringLiteral("p");
    delta.frequency = 14.2;
    delta.rxAntenna = QStringLiteral("ANT1");
    delta.inUse = true;
    emit backend->sliceChanged(0, delta);
    DiversityModel model(radio);
    model.setSliceSource([&radio] { return radio.slice(0); });
    StripDiversityPanel page;
    page.setModel(&model);
    page.resize(500, 400);
    page.show();
    const auto button = [&page](const char* name) { return page.findChild<QPushButton*>(QLatin1String(name)); };
    const auto words = [&page](const char* name) { return page.findChild<QLabel*>(QLatin1String(name))->text(); };
    auto* automatic = button("aetherDiversityAutoEsc");
    QVERIFY(!automatic->isEnabled() && !automatic->isChecked());
    QCOMPARE(automatic->toolTip(), model.reasonAgainst());
    QCOMPARE(words("aetherDiversityStatus"), QStringLiteral("Off"));
    QVERIFY(!button("aetherDiversityCompare")->isEnabled());
    QVERIFY(!button("aetherDiversityShow")->isEnabled());
    QCOMPARE(words("aetherDiversityDetail"), model.reasonAgainst());
    QVERIFY(button("aetherDiversityDiv")->isEnabled() && !button("aetherDiversityDiv")->isChecked());
    auto* phase = knobNamed(page, QStringLiteral("Phase"));
    auto* gain = knobNamed(page, QStringLiteral("Gain"));
    QVERIFY(phase && gain && !phase->isEnabled());

    // Showing what the slice has must not write it back, rounded.
    delta.diversity = delta.diversityParent = true;
    delta.esc = true;
    delta.escPhaseShift = 1.2345;
    delta.escGain = 0.777;
    emit backend->sliceChanged(0, delta);
    page.refresh();
    QVERIFY(phase->isEnabled() && button("aetherDiversityDiv")->isChecked());
    QCOMPARE(radio.slice(0)->escPhaseShift(), 1.2345f);
    QCOMPARE(radio.slice(0)->escGain(), 0.777f);
    QCOMPARE(words("aetherDiversityStatus"), QStringLiteral("You have the controls"));

    backend->caps.diversityControl.reset();  // another radio
    emit backend->capabilitiesChanged();
    page.refresh();
    QVERIFY(!button("aetherDiversityDiv")->isEnabled());
}

void RxShowcaseUiTest::diversityPictureShowsWhatWasMeasured()
{
    DiversityView view;
    view.resize(500, 280);
    view.setAntennas(QStringLiteral("ANT1"), QStringLiteral("ANT2"));
    view.setMessage(QStringLiteral("Measuring"));
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QVERIFY(!view.hasMap() && !view.gainDb());
    QCOMPARE(view.spokenState(), QStringLiteral("Measuring"));

    // Good at 90 degrees, bad opposite.
    DiversityView::Sample now;
    now.picture = {8.0, 12.0, 10.5, 10.5, std::vector<float>(72 * 21)};
    for (int i = 0; i < 72; ++i) {
        for (int k = 0; k < 21; ++k) {
            now.picture.map[static_cast<std::size_t>(i * 21 + k)] =
                static_cast<float>(0.6 * k * std::sin(i * 5.0 * std::numbers::pi / 180.0));
        }
    }
    now.phaseRad = std::numbers::pi / 2.0;
    now.gain = 1.0;
    view.setSetting(now.phaseRad, now.gain, true);
    view.setSamples({std::nullopt, now}, now);
    QVERIFY(view.hasMap());
    // Against the better antenna, not the first: nothing is glossed over.
    QCOMPARE(view.gainDb().value(), -1.5);
    QVERIFY(view.spokenState().contains(QStringLiteral("ANT2")));
    const QPointF good = view.dot();
    view.setSetting(3.0 * std::numbers::pi / 2.0, 1.0, false);
    const QPointF bad = view.dot();
    QVERIFY(good.x() > bad.x() && std::abs(good.y() - bad.y()) < 0.01);
    view.setSetting(0.0, 0.0, false);
    const QImage shot = view.grab().toImage();
    const double scale = shot.devicePixelRatio();
    const auto color = [&](const QPointF& p) { return shot.pixelColor((p * scale).toPoint() + QPoint(4, 7)); };
    QVERIFY(color(good).blue() > color(bad).blue() + 30);
}

void RxShowcaseUiTest::aetherAgcSaysWhyNot()
{
    OwnAgc agc;
    auto* aether = agc.named<QPushButton>("aetherAgcUseAether");
    agc.backend->report(1, false);  // a second slice is heard
    agc.page.refresh();
    QVERIFY(!aether->isEnabled());
    QVERIFY(!aether->toolTip().isEmpty());
    QCOMPARE(aether->accessibleDescription(), agc.controller.reasonAgainst());
    agc.backend->report(1, true);
    agc.page.refresh();
    aether->click();
    QVERIFY(agc.controller.isOn());
    agc.backend->report(1, false);
    agc.controller.look();
    QVERIFY(!aether->isChecked());
    QCOMPARE(agc.title(), QStringLiteral("AetherAGC went off"));
    QVERIFY(agc.detail().contains(agc.controller.lastNote()));
}

void RxShowcaseUiTest::aetherAgcsPictureIsWhatItDid()
{
    OwnAgc agc;
    AudioEngineRatesTestAccess::openOutput(agc.audio);
    agc.controller.setThresholdDb(-60.0);
    agc.named<QPushButton>("aetherAgcUseAether")->click();
    auto* view = agc.page.findChild<AetherAgcView*>();
    QByteArray quiet(kBlock * 2 * static_cast<int>(sizeof(float)), 0);
    auto* x = reinterpret_cast<float*>(quiet.data());
    for (int i = 0; i < kBlock * 2; ++i) x[i] = (i / 2) % 2 ? 1.0e-4f : -1.0e-4f;  // -80 dBFS
    QVERIFY(QTest::qWaitFor([&] {
        AudioEngineRatesTestAccess::receive(agc.audio, quiet);
        AetherAgcLive live;
        return agc.audio.readAetherAgc(live) && live.columns > 10 && view->gainDb() > 1.0f;
    }, 5000));
    AetherAgcLive live;
    QVERIFY(agc.audio.readAetherAgc(live));
    QVERIFY(std::abs(view->gainDb() - live.ring[(live.columns - 1) % AetherAgcLive::kKept].gainDb) < 1.0f);
    QVERIFY(view->spokenState().contains(QString::number(qRound(view->gainDb()))));
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("rx-showcase-ui"));
    QApplication app(argc, argv);
    if (!profile.isValid()) {
        return 1;
    }
    AppSettings::instance().load();
    RxShowcaseUiTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "rx_showcase_ui_test.moc"
