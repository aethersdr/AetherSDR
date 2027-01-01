// The pictures on AetherRX's pages: before and after the noise reduction are
// the same moment, the gate's curve is what the gate does, both move only with
// audio, and the Gate page's controls do what they did in the Classic look.
// No radio, no audio device, isolated settings.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientEq.h"
#include "core/ClientGate.h"
#include "core/dsp/NrTap.h"
#include "gui/ClientCompKnob.h"
#include "gui/GateView.h"
#include "gui/NrView.h"
#include "gui/StageControls.h"
#include "gui/StripGatePanel.h"

#include <QAccessible>
#include <QApplication>
#include <QBuffer>
#include <QDeadlineTimer>
#include <QLineEdit>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QSlider>
#include <QtTest>

#include <algorithm>
#include <cmath>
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
