// The pictures on AetherTX's stage pages: they draw what the audio meets, move only with audio, say in words what they show, and
// leave every control doing what it does in the look AetherRX keeps.
// No radio, no audio device, isolated settings.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientComp.h"
#include "core/ClientFinalLimiter.h"
#include "core/ClientTube.h"
#include "core/ClientTxTestTone.h"
#include "core/ClientQuindarTone.h"
#include "gui/ClientCompEditorCanvas.h"
#include "gui/ClientTubeCurveWidget.h"
#include "gui/CompView.h"
#include "gui/OutputView.h"
#include "gui/StripCompPanel.h"
#include "gui/StripFinalOutputPanel.h"
#include "gui/StripTubePanel.h"
#include "gui/TubeView.h"

#include <QAccessible>
#include <QApplication>
#include <QButtonGroup>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QWheelEvent>
#include <QtTest>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

using namespace AetherSDR;

namespace {

constexpr int kRate = 48000;

// `ms` of a sine at `peak` through a stage, stereo. The highest output of the
// last fifth, once the stage has settled.
template <typename Stage>
float play(Stage& stage, float peak, int ms, double hz = 700.0)
{
    const int frames = kRate / 1000 * ms;
    std::vector<float> audio(static_cast<std::size_t>(frames) * 2);
    for (int i = 0; i < frames; ++i) {
        const auto k = static_cast<std::size_t>(i) * 2;
        audio[k] = audio[k + 1] =
            peak * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * i / kRate));
    }
    for (int at = 0; at < frames; at += 240) {
        stage.process(audio.data() + at * 2, std::min(240, frames - at), 2);
    }
    float highest = 0.0f;
    for (std::size_t i = audio.size() / 5 * 4; i < audio.size(); ++i) {
        highest = std::max(highest, std::abs(audio[i]));
    }
    return highest;
}

double toDb(float lin)
{
    return 20.0 * std::log10(static_cast<double>(std::max(lin, 1e-6f)));
}

// Every key and the wheel on every control of a page, the same each time.
void workEveryControl(QWidget& page)
{
    for (auto* knob : page.findChildren<ClientCompKnob*>()) {
        QTest::keyClick(knob, Qt::Key_Up);
        QTest::keyClick(knob, Qt::Key_PageUp);
        if (auto* edit = knob->findChild<QLineEdit*>()) {
            edit->setText(QStringLiteral("3.5"));
            QTest::keyClick(edit, Qt::Key_Return);
        }
        QTest::keyClick(knob, Qt::Key_Down);
    }
    for (auto* slider : page.findChildren<QSlider*>()) {
        QTest::keyClick(slider, Qt::Key_PageDown);
    }
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->isCheckable() && button->objectName() != QLatin1String("aetherTxRn2")) {
            button->click();
        }
    }
    for (auto* meter : page.findChildren<ClientCompMeter*>()) {
        QTest::keyClick(meter, Qt::Key_PageUp);
        QTest::keyClick(meter, Qt::Key_Down);
    }
    if (auto* fader = page.findChild<ClientCompThresholdFader*>()) {
        const QPointF middle = QRectF(fader->rect()).center();
        QWheelEvent wheel(middle, fader->mapToGlobal(middle), {}, {0, 120}, Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(fader, &wheel);
    }
}

std::vector<float> settingsOf(const ClientComp& c)
{
    return {c.thresholdDb(), c.ratio(), c.attackMs(), c.releaseMs(), c.kneeDb(), c.makeupDb(),
            c.driveDb(), static_cast<float>(c.phaseRotatorStages()), c.limiterCeilingDb(),
            c.limiterEnabled() ? 1.0f : 0.0f};
}

std::vector<float> settingsOf(const ClientTube& t)
{
    return {static_cast<float>(t.model()), t.driveDb(), t.biasAmount(), t.tone(),
            t.outputGainDb(), t.dryWet(), t.envelopeAmount(), t.releaseMs()};
}

// What a screen reader gets for each control, in order. The picture itself,
// new in this look, is left out.
QStringList spoken(QWidget& page)
{
    QStringList lines;
    for (auto* w : page.findChildren<QWidget*>()) {
        if (qobject_cast<StageView*>(w) || qobject_cast<ClientCompEditorCanvas*>(w)
            || qobject_cast<ClientTubeCurveWidget*>(w)) {
            continue;
        }
        QAccessibleInterface* a = QAccessible::queryAccessibleInterface(w);
        if (a && !a->text(QAccessible::Name).isEmpty()) {
            lines << QStringLiteral("%1|%2|%3|%4|%5|%6")
                         .arg(QLatin1String(w->metaObject()->className()), w->objectName())
                         .arg(int(a->role()))
                         .arg(a->text(QAccessible::Name), a->text(QAccessible::Value), w->toolTip())
                + QString::number(int(w->focusPolicy()));
        }
    }
    return lines;
}

struct Comp {
    AudioEngine audio;
    ClientComp& dsp{*audio.clientCompTx()};
    StripCompPanel page{&audio, nullptr, StageLook::Light};
    CompView* view{page.findChild<CompView*>()};
    Comp()
    {
        dsp.prepare(kRate);
        dsp.setEnabled(true);
        view->setMotionPreference(Qt::MotionPreference::NoPreference);
        page.resize(500, 400);
    }
};

struct Tube {
    AudioEngine audio;
    ClientTube& dsp{*audio.clientTubeTx()};
    StripTubePanel page{&audio, nullptr, StageLook::Light};
    TubeView* view{page.findChild<TubeView*>()};
    Tube()
    {
        dsp.prepare(kRate);
        dsp.setEnabled(true);
        view->setMotionPreference(Qt::MotionPreference::NoPreference);
        page.resize(500, 400);
    }
};

struct Output {
    AudioEngine audio;
    ClientFinalLimiter& dsp{*audio.clientFinalLimiterTx()};
    StripFinalOutputPanel page{&audio};
    OutputView* view{page.findChild<OutputView*>()};
    Output()
    {
        dsp.prepare(kRate);
        dsp.setEnabled(true);
        page.syncControlsFromEngine();
        view->setMotionPreference(Qt::MotionPreference::NoPreference);
        page.resize(500, 270);
    }
    QPushButton* button(const QString& text) const
    {
        for (auto* b : page.findChildren<QPushButton*>()) {
            if (b->text() == text) {
                return b;
            }
        }
        return nullptr;
    }
    ClientCompKnob* knob(const QString& name) const
    {
        for (auto* k : page.findChildren<ClientCompKnob*>()) {
            const auto* a = QAccessible::queryAccessibleInterface(k);
            if (a && a->text(QAccessible::Name).contains(name)) {
                return k;
            }
        }
        return nullptr;
    }
    // The reading above the name `tag`.
    double reading(const QString& tag) const
    {
        for (auto* name : page.findChildren<QLabel*>()) {
            if (name->text() != tag) {
                continue;
            }
            for (auto* value : page.findChildren<QLabel*>()) {
                if (value != name && value->toolTip() == name->toolTip()) {
                    bool number = false;
                    const double shown = value->text().toDouble(&number);
                    return number ? shown : -999.0;
                }
            }
        }
        return -999.0;
    }
};

}  // namespace

class TxShowcaseUiTest : public QObject {
    Q_OBJECT

private slots:
    void init();
    void aetherRxKeepsItsLook();
    void theCompressorsControlsAreTheSame();
    void theTubesControlsAreTheSame();
    void theCompressorsCurveIsWhatTheAudioMeets_data();
    void theCompressorsCurveIsWhatTheAudioMeets();
    void theTubesCurveIsWhatTheAudioMeets_data();
    void theTubesCurveIsWhatTheAudioMeets();
    void theHarmonicsAreTheTubes();
    void aPictureMovesOnlyWithAudio();
    void aPictureHasATimerOnlyWhileVisibleAndRunning();
    void theReadingIsTheStages();
    void theLoudPartComesOutNarrower();
    void thePicturesSpeak();
    void thresholdAndRatioCanBeDragged();
    void theMetersRestWhenTheAudioStops();
    void reducedMotionDoesNotGlide();
    void finalOutputsControlsReachTheLimiter();
    void theHorizonIsTheCeiling();
    void theCeilingCanBeDraggedInThePicture();
    void holdCatchesPeaksFromBehindAnotherTab();
};

// Every test starts from the defaults.
void TxShowcaseUiTest::init()
{
    for (const char* key : {"Enabled", "ThresholdDb", "Ratio", "AttackMs", "ReleaseMs", "KneeDb",
                            "MakeupDb", "LimEnabled", "LimCeilingDb", "DriveDb",
                            "PhaseRotatorStages"}) {
        AppSettings::instance().remove(QStringLiteral("ClientCompTx") + QLatin1String(key));
    }
    for (const char* key : {"Enabled", "Model", "DriveDb", "Bias", "Tone", "OutputDb", "DryWet",
                            "Envelope", "ReleaseMs"}) {
        AppSettings::instance().remove(QStringLiteral("ClientTubeTx") + QLatin1String(key));
    }
    AppSettings::instance().remove(QStringLiteral("ClientFinalLimiterTx"));
    AppSettings::instance().remove(QStringLiteral("QuindarEnabled"));
}

void TxShowcaseUiTest::aetherRxKeepsItsLook()
{
    AudioEngine audio;
    StripCompPanel comp(&audio);
    StripTubePanel tube(&audio);
    QVERIFY(comp.findChild<ClientCompEditorCanvas*>());
    QVERIFY(tube.findChild<ClientTubeCurveWidget*>());
    for (QWidget* page : {static_cast<QWidget*>(&comp), static_cast<QWidget*>(&tube)}) {
        QVERIFY(!page->findChild<StageView*>());
        for (auto* w : page->findChildren<QWidget*>()) {
            QVERIFY(!dynamic_cast<LightKnob*>(w) && !dynamic_cast<LightCompMeter*>(w)
                    && !dynamic_cast<LightThresholdFader*>(w) && !dynamic_cast<LightLevelMeter*>(w)
                    && !dynamic_cast<LightLimiterButton*>(w));
        }
    }
}

void TxShowcaseUiTest::theCompressorsControlsAreTheSame()
{
    AudioEngine before;
    AudioEngine now;
    StripCompPanel classic(&before);
    StripCompPanel light(&now, nullptr, StageLook::Light);
    const auto fresh = settingsOf(*now.clientCompTx());
    QCOMPARE(fresh, settingsOf(*before.clientCompTx()));
    QCOMPARE(spoken(light), spoken(classic));
    workEveryControl(classic);
    workEveryControl(light);
    const auto worked = settingsOf(*now.clientCompTx());
    QCOMPARE(worked, settingsOf(*before.clientCompTx()));
    for (std::size_t i = 0; i < fresh.size(); ++i) {
        QVERIFY2(worked[i] != fresh[i], qPrintable(QStringLiteral("setting %1").arg(i)));
    }
    QCOMPARE(spoken(light), spoken(classic));
}

void TxShowcaseUiTest::theTubesControlsAreTheSame()
{
    AudioEngine before;
    AudioEngine now;
    StripTubePanel classic(&before);
    StripTubePanel light(&now, nullptr, StageLook::Light);
    const auto fresh = settingsOf(*now.clientTubeTx());
    QCOMPARE(fresh, settingsOf(*before.clientTubeTx()));
    QCOMPARE(spoken(light), spoken(classic));
    workEveryControl(classic);
    workEveryControl(light);
    const auto worked = settingsOf(*now.clientTubeTx());
    QCOMPARE(worked, settingsOf(*before.clientTubeTx()));
    for (std::size_t i = 0; i < fresh.size(); ++i) {
        QVERIFY2(worked[i] != fresh[i], qPrintable(QStringLiteral("setting %1").arg(i)));
    }
    QCOMPARE(spoken(light), spoken(classic));
}

void TxShowcaseUiTest::theCompressorsCurveIsWhatTheAudioMeets_data()
{
    QTest::addColumn<float>("makeup");
    QTest::addColumn<float>("drive");
    QTest::addColumn<bool>("limiter");
    QTest::newRow("plain") << 0.0f << 0.0f << true;
    QTest::newRow("makeup") << 9.0f << 0.0f << false;
    // Drive counts twice: into the curve, and again behind it.
    QTest::newRow("drive") << 0.0f << 6.0f << false;
    QTest::newRow("into the limiter") << 20.0f << 6.0f << true;
}

void TxShowcaseUiTest::theCompressorsCurveIsWhatTheAudioMeets()
{
    QFETCH(float, makeup);
    QFETCH(float, drive);
    QFETCH(bool, limiter);
    Comp t;
    t.dsp.setThresholdDb(-24.0f);
    t.dsp.setRatio(5.0f);
    t.dsp.setKneeDb(10.0f);
    t.dsp.setAttackMs(0.1f);
    t.dsp.setReleaseMs(2000.0f);
    t.dsp.setMakeupDb(makeup);
    t.dsp.setDriveDb(drive);
    t.dsp.setLimiterEnabled(limiter);
    t.dsp.setLimiterCeilingDb(-6.0f);
    t.view->syncSettings();
    for (const float in : {-50.0f, -30.0f, -24.0f, -15.0f, -8.0f}) {
        t.dsp.reset();
        const double out = toDb(play(t.dsp, std::pow(10.0f, in / 20.0f), 400));
        // The plot's input axis is the detector's, behind Drive.
        const double drawn = t.view->outputDb(static_cast<double>(in + drive));
        QVERIFY2(std::abs(out - drawn) < 0.4,
                 qPrintable(QStringLiteral("in %1 heard %2 drawn %3").arg(in).arg(out).arg(drawn)));
    }
}

void TxShowcaseUiTest::theTubesCurveIsWhatTheAudioMeets_data()
{
    QTest::addColumn<int>("model");
    QTest::addColumn<float>("drive");
    QTest::addColumn<float>("wet");
    QTest::newRow("A") << 0 << 12.0f << 1.0f;
    QTest::newRow("B") << 1 << 9.0f << 1.0f;
    QTest::newRow("C, mixed") << 2 << 6.0f << 0.4f;
    // Drive goes to 24 dB; the tube holds it at 20.
    QTest::newRow("A at the end of Drive") << 0 << 24.0f << 1.0f;
}

void TxShowcaseUiTest::theTubesCurveIsWhatTheAudioMeets()
{
    QFETCH(int, model);
    QFETCH(float, drive);
    QFETCH(float, wet);
    Tube t;
    t.dsp.setModel(static_cast<ClientTube::Model>(model));
    t.dsp.setDriveDb(drive);
    t.dsp.setBiasAmount(0.3f);
    t.dsp.setDryWet(wet);
    t.dsp.setTone(0.0f);
    t.dsp.setEnvelopeAmount(0.0f);
    t.dsp.setOutputGainDb(0.0f);
    t.view->syncSettings();
    std::vector<float> ramp(2002);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ramp[i] = static_cast<float>(i / 2) / 500.0f - 1.0f;
    }
    const std::vector<float> in = ramp;
    t.dsp.process(ramp.data(), 1001, 2);
    TubeLive live;
    QVERIFY(t.dsp.readLive(live));
    // At rest the picture draws the drive this sets.
    QVERIFY(std::abs(t.view->setDriveDb() - static_cast<double>(live.driveDb)) < 0.01);
    for (std::size_t i = 0; i < ramp.size(); i += 2) {
        const double drawn = t.view->outputFor(static_cast<double>(in[i]),
                                               static_cast<double>(live.driveDb));
        QVERIFY(std::abs(drawn - static_cast<double>(ramp[i])) < 1e-4);
    }
}

void TxShowcaseUiTest::theHarmonicsAreTheTubes()
{
    Tube t;
    t.dsp.setModel(ClientTube::Model::C);
    t.dsp.setDriveDb(6.0f);
    t.dsp.setBiasAmount(0.2f);
    t.dsp.setTone(0.0f);
    t.dsp.setEnvelopeAmount(0.0f);
    t.dsp.setOutputGainDb(0.0f);
    t.dsp.setDryWet(1.0f);
    t.view->syncSettings();
    // 480 Hz: a hundred samples a cycle.
    std::vector<float> tone(200);
    for (int i = 0; i < 100; ++i) {
        const auto k = static_cast<std::size_t>(i) * 2;
        tone[k] = tone[k + 1] = 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * i / 100.0));
    }
    t.dsp.process(tone.data(), 100, 2);
    const auto partial = [&](int order) {
        double re = 0.0;
        double im = 0.0;
        for (int i = 0; i < 100; ++i) {
            const double a = 2.0 * std::numbers::pi * order * i / 100.0;
            re += static_cast<double>(tone[static_cast<std::size_t>(i) * 2]) * std::cos(a);
            im += static_cast<double>(tone[static_cast<std::size_t>(i) * 2]) * std::sin(a);
        }
        return std::hypot(re, im);
    };
    const TubeView::Harmonics drawn = t.view->harmonicsFor(0.5, 6.0);
    for (int i = 0; i < TubeView::kHarmonics; ++i) {
        const double heard = 20.0 * std::log10(partial(TubeView::kFirstHarmonic + i) / partial(1));
        if (heard > -55.0) {
            QVERIFY2(std::abs(heard - static_cast<double>(drawn[static_cast<std::size_t>(i)])) < 0.3,
                     qPrintable(QStringLiteral("harmonic %1 heard %2 drawn %3")
                                    .arg(i + 2).arg(heard)
                                    .arg(static_cast<double>(drawn[static_cast<std::size_t>(i)]))));
        }
    }
    QVERIFY(drawn[0] > -30.0f);
}

void TxShowcaseUiTest::aPictureMovesOnlyWithAudio()
{
    Comp c;
    Tube t;
    c.page.syncControlsFromEngine();
    c.view->setRunning(true);
    t.view->setRunning(true);
    qint64 now = 1000;
    const auto same = [&](StageView* view) {
        const QImage before = view->grab().toImage();
        view->frame(now += StageView::kFrameMs);
        return view->grab().toImage() == before;
    };
    QVERIFY(same(c.view));
    QVERIFY(same(t.view));
    play(c.dsp, 0.5f, 60);
    play(t.dsp, 0.5f, 60);
    QVERIFY(!same(c.view));
    QVERIFY(!same(t.view));
    // Silence that keeps coming is not a voice.
    for (int i = 0; i < 400; ++i) {
        play(c.dsp, 0.0f, 33);
        play(t.dsp, 0.0f, 33);
        now += StageView::kFrameMs;
        c.view->frame(now);
        t.view->frame(now);
    }
    QVERIFY(same(c.view));
    QVERIFY(same(t.view));
}

void TxShowcaseUiTest::aPictureHasATimerOnlyWhileVisibleAndRunning()
{
    Tube t;
    QVERIFY(!t.view->isPolling());
    t.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&t.page));
    QTRY_VERIFY(t.view->isPolling());
    QVERIFY(!t.view->isAnimating());
    QTRY_VERIFY((play(t.dsp, 0.5f, 33), t.view->isAnimating()));
    QTRY_VERIFY(!t.view->isAnimating());
    QVERIFY(t.view->isPolling());
    t.dsp.setEnabled(false);
    QTRY_VERIFY(!t.view->isPolling());
    t.dsp.setEnabled(true);
    QTRY_VERIFY(t.view->isPolling());
    t.page.hide();
    QVERIFY(!t.view->isPolling());
}

void TxShowcaseUiTest::theReadingIsTheStages()
{
    Comp c;
    c.dsp.setThresholdDb(-30.0f);
    c.dsp.setRatio(4.0f);
    c.dsp.setAttackMs(0.1f);
    c.page.syncControlsFromEngine();
    qint64 now = 1000;
    for (int i = 0; i < 20; ++i) {
        play(c.dsp, 0.5f, 33);
        c.view->frame(now += StageView::kFrameMs);
    }
    QVERIFY(c.dsp.gainReductionDb() < -10.0f);
    QVERIFY2(std::abs(c.view->shownReductionDb() + c.dsp.gainReductionDb()) < 0.3f,
             qPrintable(c.view->spokenState()
                        + QString::number(static_cast<double>(c.dsp.gainReductionDb()))));
}

void TxShowcaseUiTest::theLoudPartComesOutNarrower()
{
    // Tones from -30 to -6 dB over a threshold of -30: 24 dB of loudness, a
    // quarter of it left at 4:1. Makeup moves it and does not widen it.
    Comp c;
    c.dsp.setThresholdDb(-30.0f);
    c.dsp.setRatio(4.0f);
    c.dsp.setKneeDb(0.0f);
    c.dsp.setAttackMs(0.1f);
    c.dsp.setReleaseMs(5.0f);
    c.dsp.setMakeupDb(6.0f);
    c.page.syncControlsFromEngine();
    qint64 now = 1000;
    for (int round = 0; round < 6; ++round) {
        for (int db = -30; db <= -6; db += 3) {
            for (int i = 0; i < 3; ++i) {
                play(c.dsp, std::pow(10.0f, static_cast<float>(db) / 20.0f), 33, 2000.0);
                c.view->frame(now += StageView::kFrameMs);
            }
        }
    }
    const float in = c.view->loudSpanDb(false);
    const float out = c.view->loudSpanDb(true);
    QVERIFY2(std::abs(in - 24.0f) < 1.5f, qPrintable(QString::number(static_cast<double>(in))));
    QVERIFY2(std::abs(out - 6.0f) < 1.5f, qPrintable(QString::number(static_cast<double>(out))));
}

void TxShowcaseUiTest::thePicturesSpeak()
{
    Comp c;
    Tube t;
    for (StageView* view : {static_cast<StageView*>(c.view), static_cast<StageView*>(t.view)}) {
        QAccessibleInterface* a = QAccessible::queryAccessibleInterface(view);
        QVERIFY(a);
        QCOMPARE(a->role(), QAccessible::Graphic);
        QVERIFY(!a->text(QAccessible::Name).isEmpty());
        QCOMPARE(a->text(QAccessible::Value), view->spokenState());
    }
    c.dsp.setEnabled(false);
    c.page.syncControlsFromEngine();
    QCOMPARE(c.view->spokenState(), QStringLiteral("Compressor off"));
    c.dsp.setEnabled(true);
    c.page.syncControlsFromEngine();
    QCOMPARE(c.view->spokenState(), QStringLiteral("No audio"));
    c.dsp.setThresholdDb(-40.0f);
    for (int i = 0; i < 10; ++i) {
        play(c.dsp, 0.5f, 33);
        c.view->frame(1000 + i * StageView::kFrameMs);
    }
    QVERIFY(c.view->spokenState().startsWith(QStringLiteral("Reducing by ")));
    t.dsp.setDriveDb(12.0f);
    t.dsp.setEnvelopeAmount(0.0f);
    t.page.syncControlsFromEngine();
    for (int i = 0; i < 20; ++i) {
        play(t.dsp, 0.5f, 33);
        t.view->frame(1000 + i * StageView::kFrameMs);
    }
    QVERIFY2(t.view->spokenState().startsWith(QStringLiteral("Driving at 12.0 dB, strongest harmonic 3")),
             qPrintable(t.view->spokenState()));
}

void TxShowcaseUiTest::thresholdAndRatioCanBeDragged()
{
    Comp c;
    c.dsp.setThresholdDb(-30.0f);
    c.dsp.setRatio(4.0f);
    c.dsp.setKneeDb(0.0f);
    c.page.show();
    c.page.syncControlsFromEngine();
    const double width = c.view->width() - 2.0;
    const auto xFor = [&](double db) { return qRound(1.0 + (db + 60.0) / 60.0 * width); };
    const int low = c.view->height() - CompView::kBottomInset - 8;
    // The guide line, near its foot.
    QTest::mousePress(c.view, Qt::LeftButton, {}, {xFor(-30.0), low});
    QTest::mouseMove(c.view, {xFor(-18.0), low});
    QTest::mouseRelease(c.view, Qt::LeftButton, {}, {xFor(-18.0), low});
    QVERIFY2(std::abs(c.dsp.thresholdDb() + 18.0f) < 0.5f,
             qPrintable(QString::number(static_cast<double>(c.dsp.thresholdDb()))));
    QVERIFY(std::abs(c.page.findChild<ClientCompThresholdFader*>()->thresholdDb()
                     - c.dsp.thresholdDb()) < 0.01f);
    // The ring on the knee, 100 px up: twice the ratio.
    c.view->syncSettings();
    const double plotHeight = c.view->height() - StageView::kTopInset - CompView::kBottomInset;
    const double threshold = static_cast<double>(c.dsp.thresholdDb());
    const QPoint ring(xFor(threshold), qRound(StageView::kTopInset + -c.view->outputDb(threshold)
                                                                         / 60.0 * plotHeight));
    QTest::mousePress(c.view, Qt::LeftButton, {}, ring);
    QTest::mouseMove(c.view, ring - QPoint(0, 100));
    QTest::mouseRelease(c.view, Qt::LeftButton, {}, ring - QPoint(0, 100));
    QVERIFY(std::abs(c.dsp.ratio() - 8.0f) < 0.05f);
    // Anywhere else is no handle.
    QTest::mouseClick(c.view, Qt::LeftButton, {}, {xFor(-50.0), low});
    QVERIFY(std::abs(c.dsp.thresholdDb() + 18.0f) < 0.5f);
}

void TxShowcaseUiTest::theMetersRestWhenTheAudioStops()
{
    Comp c;
    c.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&c.page));
    auto* button = c.page.findChild<ClientCompLimiterButton*>();
    const auto lit = [&] { return button->grab().toImage(); };
    const QImage rest = lit();
    c.dsp.setMakeupDb(24.0f);
    c.dsp.setLimiterEnabled(true);
    QTRY_VERIFY((play(c.dsp, 0.9f, 33), lit() != rest));
    // process() is not called any more, and its last reading stays.
    QVERIFY(c.dsp.limiterActive());
    QTRY_VERIFY(lit() == rest);
}

void TxShowcaseUiTest::reducedMotionDoesNotGlide()
{
    const auto afterOneFrame = [](Qt::MotionPreference preference) {
        Comp c;
        c.dsp.setThresholdDb(-40.0f);
        c.dsp.setAttackMs(0.1f);
        c.page.syncControlsFromEngine();
        c.view->setMotionPreference(preference);
        play(c.dsp, 0.5f, 100);
        c.view->frame(1000);
        return std::pair{c.view->reductionDb(), c.dsp.gainReductionDb()};
    };
    const auto [still, applied] = afterOneFrame(Qt::MotionPreference::ReducedMotion);
    QVERIFY2(std::abs(still + applied) < 0.3f,
             qPrintable(QStringLiteral("%1 %2").arg(still).arg(applied)));
    const auto [gliding, same] = afterOneFrame(Qt::MotionPreference::NoPreference);
    QVERIFY(gliding < still - 1.0f);
    QVERIFY(std::abs(same - applied) < 0.01f);
}

void TxShowcaseUiTest::finalOutputsControlsReachTheLimiter()
{
    Output o;
    for (const char* text : {"LIM", "DC"}) {
        QPushButton* b = o.button(QLatin1String(text));
        QVERIFY(b && b->isCheckable() && b->isChecked() && !b->toolTip().isEmpty());
        QVERIFY(b->focusPolicy() & Qt::TabFocus);
        QTest::keyClick(b, Qt::Key_Space);
    }
    QVERIFY(!o.dsp.isEnabled());
    QVERIFY(!o.dsp.dcBlockEnabled());
    QVERIFY(!o.view->isRunning());
    QCOMPARE(o.view->spokenState(), QStringLiteral("Limiter off"));
    o.button(QStringLiteral("LIM"))->click();
    QVERIFY(o.dsp.isEnabled());
    QVERIFY(o.view->isRunning());
    for (const char* text : {"TONE", "QUIN"}) {
        QPushButton* b = o.button(QLatin1String(text));
        QVERIFY(b && b->isCheckable() && b->contextMenuPolicy() == Qt::CustomContextMenu);
        b->setChecked(true);
    }
    QVERIFY(o.audio.clientTxTestTone()->isEnabled());
    QVERIFY(o.audio.clientQuindarTone()->isEnabled());
    o.audio.clientTxTestTone()->setEnabled(false);
    QVERIFY(o.button(QStringLiteral("OVR")) && o.button(QStringLiteral("HOLD"))->isCheckable());

    ClientCompKnob* trim = o.knob(QStringLiteral("Trim"));
    ClientCompKnob* ahead = o.page.findChild<ClientCompKnob*>(QStringLiteral("aetherTxFinalLookahead"));
    QVERIFY(trim && ahead);
    const auto range = [](ClientCompKnob* knob) {
        auto* v = QAccessible::queryAccessibleInterface(knob)->valueInterface();
        return std::pair{v->minimumValue().toFloat(), v->maximumValue().toFloat()};
    };
    QVERIFY(range(trim) == std::pair(-12.0f, 12.0f));
    QVERIFY(range(ahead) == std::pair(0.0f, ClientFinalLimiter::kMaxLookaheadMs));
    QTest::keyClick(trim, Qt::Key_End);
    QTest::keyClick(ahead, Qt::Key_End);
    QCOMPARE(o.dsp.outputTrimDb(), 12.0f);
    QCOMPARE(o.dsp.lookaheadMs(), ClientFinalLimiter::kMaxLookaheadMs);
}

void TxShowcaseUiTest::theHorizonIsTheCeiling()
{
    // A tone 9 dB over the ceiling: 9 dB held back, and the peak on the line.
    Output o;
    o.dsp.setCeilingDb(-10.0f);
    o.dsp.setDcBlockEnabled(false);
    o.page.syncControlsFromEngine();
    QCOMPARE(o.view->spokenState(), QStringLiteral("No audio"));
    qint64 now = 1000;
    for (int i = 0; i < 30; ++i) {
        play(o.dsp, std::pow(10.0f, -1.0f / 20.0f), 33, 1000.0);
        o.view->frame(now += StageView::kFrameMs);
    }
    QCOMPARE(o.view->spokenState(), QStringLiteral("Holding back 9.0 dB, peak -10.0 dB"));
    // The meter beside it stands on the same scale.
    QVERIFY(std::abs(OutputView::heightOf(OutputView::kTopDb) - 1.0) < 1e-9);
    QVERIFY(std::abs(OutputView::heightOf(OutputView::kTopDb - 40.0) - 0.1) < 1e-9);
    // Under the ceiling, nothing is held back.
    for (int i = 0; i < 40; ++i) {
        play(o.dsp, 0.1f, 33, 1000.0);
        o.view->frame(now += StageView::kFrameMs);
    }
    QCOMPARE(o.view->spokenState(), QStringLiteral("Under the ceiling, peak -20.0 dB"));
    // The audio stops, and so does the picture.
    o.view->frame(now += 400);
    const QImage rest = o.view->grab().toImage();
    o.view->frame(now += StageView::kFrameMs);
    QCOMPARE(o.view->grab().toImage(), rest);
    QCOMPARE(o.view->spokenState(), QStringLiteral("No audio"));
}

void TxShowcaseUiTest::theCeilingCanBeDraggedInThePicture()
{
    Output o;
    o.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&o.page));
    const double top = OutputView::kFieldTop;
    const double bottom = o.view->height() - OutputView::kBottomInset;
    const auto y = [&](double db) {
        return qRound(bottom - OutputView::heightOf(db) * (bottom - top));
    };
    const QPoint from(120, y(static_cast<double>(o.dsp.ceilingDb())));
    // Away from the line, a press does nothing.
    QTest::mousePress(o.view, Qt::LeftButton, {}, {120, y(-20.0)});
    QTest::mouseMove(o.view, {120, y(-6.0)});
    QTest::mouseRelease(o.view, Qt::LeftButton, {}, {120, y(-6.0)});
    QCOMPARE(o.dsp.ceilingDb(), ClientFinalLimiter::kDefaultCeilingDb);
    QTest::mousePress(o.view, Qt::LeftButton, {}, from);
    QTest::mouseMove(o.view, {120, y(-6.0)});
    QVERIFY2(std::abs(o.dsp.ceilingDb() + 6.0f) < 0.4f,
             qPrintable(QString::number(static_cast<double>(o.dsp.ceilingDb()))));
    QTest::mouseMove(o.view, {120, static_cast<int>(bottom)});
    QCOMPARE(o.dsp.ceilingDb(), -12.0f);
    QTest::mouseRelease(o.view, Qt::LeftButton, {}, {120, static_cast<int>(bottom)});
}

void TxShowcaseUiTest::holdCatchesPeaksFromBehindAnotherTab()
{
    Output o;
    auto* timer = o.page.findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
    QVERIFY(timer);
    QVERIFY(!timer->isActive());
    o.page.show();
    QTRY_VERIFY(timer->isActive());
    o.page.hide();
    QVERIFY(!timer->isActive());

    o.page.show();
    o.button(QStringLiteral("HOLD"))->setChecked(true);
    o.page.hide();
    QVERIFY(timer->isActive());
    play(o.dsp, 0.5f, 60);
    QTRY_VERIFY(o.reading(QStringLiteral("PK")) > -6.5);
    play(o.dsp, 0.0f, 60);
    QTest::qWait(300);
    QVERIFY(o.reading(QStringLiteral("PK")) > -6.5);
    o.button(QStringLiteral("HOLD"))->setChecked(false);
    QVERIFY(!timer->isActive());
}

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("tx-showcase-ui"));
    if (!settings.isValid()) { return 1; }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    TxShowcaseUiTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tx_showcase_ui_test.moc"
