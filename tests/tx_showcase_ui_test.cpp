// The pictures on AetherTX's stage pages: they draw what the audio meets, move only with audio, say in words what they show, and
// leave every control doing what it does in the Classic look.
// No radio, no audio device, isolated settings.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/AutomationServer.h"
#include "core/ClientCfc.h"
#include "core/ClientComp.h"
#include "core/ClientEq.h"
#include "core/ClientFinalLimiter.h"
#include "core/ClientMultiband.h"
#include "core/ClientPudu.h"
#include "core/ClientQuindarTone.h"
#include "core/ClientReverb.h"
#include "core/ClientTube.h"
#include "core/ClientTxTestTone.h"
#include "core/TxVoiceProcessor.h"
#include "gui/ClientChainWidget.h"
#include "gui/CfcView.h"
#include "gui/ClientCompEditorCanvas.h"
#include "gui/ClientEqIconRow.h"
#include "gui/ClientEqParamRow.h"
#include "gui/ClientTubeCurveWidget.h"
#include "gui/CompView.h"
#include "gui/EqView.h"
#include "gui/ExciterView.h"
#include "gui/MultibandView.h"
#include "gui/OutputView.h"
#include "gui/ReverbView.h"
#include "gui/StripCfcPanel.h"
#include "gui/StripCompPanel.h"
#include "gui/StripEqPanel.h"
#include "gui/StripFinalOutputPanel.h"
#include "gui/StripMultibandPanel.h"
#include "gui/StripPuduPanel.h"
#include "gui/StripReverbPanel.h"
#include "gui/StripTubePanel.h"
#include "gui/TubeView.h"
#include "core/QsoRecorder.h"
#include "models/RadioModel.h"

#include <QAccessible>
#include <QApplication>
#include <QButtonGroup>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QtTest>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <numbers>
#include <vector>

namespace AetherSDR {
class AutomationServerTestAccess {
public:
    static QJsonObject request(AutomationServer& server, const QByteArray& line)
    {
        return server.handleLine(line, nullptr);
    }
};
class AudioEngineRatesTestAccess {
public:
    static TxVoiceProcessor& chain(AudioEngine& engine) { return *engine.m_txVoiceProcessor; }
};
}  // namespace AetherSDR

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
            // The gain on the output meter: AetherTX's says its value too.
            const bool gain = qobject_cast<ClientCompMeter*>(w) != nullptr;
            lines << QStringLiteral("%1|%2|%3|%4|%5|%6")
                         .arg(QLatin1String(w->metaObject()->className()), w->objectName())
                         .arg(gain ? 0 : int(a->role()))
                         .arg(a->text(QAccessible::Name),
                              gain ? QString() : a->text(QAccessible::Value), w->toolTip())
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

struct Eq {
    AudioEngine audio;
    ClientEq& dsp{*audio.clientEqTx()};
    StripEqPanel page{&audio, nullptr, StageLook::Light};
    EqView* view{page.findChild<EqView*>()};
    ClientEqEditorCanvas* canvas{view->canvas()};
    Eq()
    {
        dsp.prepare(kRate);
        dsp.setActiveBandCount(ClientEq::kDefaultBandCount);
        for (int i = 0; i < ClientEq::kDefaultBandCount; ++i) {
            dsp.setBand(i, ClientEq::defaultBand(i));
        }
        dsp.setMasterGain(1.0f);
        dsp.setEnabled(true);
        page.resize(500, 400);
        page.showForPath(ClientEqApplet::Path::Tx);
        view->setMotionPreference(Qt::MotionPreference::NoPreference);
        // showForPath() shows it, and a covered window takes no readings.
        if (!QTest::qWaitForWindowExposed(&page)) {
            qFatal("no window");
        }
    }
    void band(int i, float hz, float db, ClientEq::FilterType type = ClientEq::FilterType::Peak)
    {
        ClientEq::BandParams b;
        b.type = type;
        b.freqHz = hz;
        b.gainDb = db;
        b.q = 1.0f;
        dsp.setBand(i, b);
    }
    // Where a level at a frequency is on the canvas.
    QPoint at(double hz, double db) const
    {
        const int plot = canvas->height() - ClientEqCurveWidget::kAudioBandStripPx;
        return {qRound(std::log10(hz / 20.0) / 3.0 * canvas->width()),
                qRound((18.0 - db) / 36.0 * plot)};
    }
};

struct Exciter {
    AudioEngine audio;
    ClientPudu& dsp{*audio.clientPuduTx()};
    StripPuduPanel page{&audio, nullptr, StageLook::Light};
    ExciterView* view{page.findChild<ExciterView*>()};
    Exciter()
    {
        dsp.prepare(kRate);
        dsp.setEnabled(true);
        page.syncControlsFromEngine();
        view->setMotionPreference(Qt::MotionPreference::NoPreference);
        page.resize(500, 400);
    }
};

struct Reverb {
    AudioEngine audio;
    ClientReverb& dsp{*audio.clientReverbTx()};
    StripReverbPanel page{&audio};
    ReverbView* view{page.findChild<ReverbView*>()};
    Reverb()
    {
        dsp.prepare(kRate);
        dsp.setEnabled(true);
        page.syncControlsFromEngine();
        view->setMotionPreference(Qt::MotionPreference::NoPreference);
        page.resize(500, 400);
    }
};

// The knob a screen reader calls `name`.
ClientCompKnob* knobNamed(const QWidget& page, const QString& name)
{
    for (auto* k : page.findChildren<ClientCompKnob*>()) {
        const auto* a = QAccessible::queryAccessibleInterface(k);
        if (a && a->text(QAccessible::Name) == name) {
            return k;
        }
    }
    return nullptr;
}

}  // namespace

template <class Control>
Control* called(const QWidget& page, const QString& name)
{
    for (auto* control : page.findChildren<Control*>()) {
        const auto* a = QAccessible::queryAccessibleInterface(control);
        if (a && a->text(QAccessible::Name) == name) {
            return control;
        }
    }
    return nullptr;
}

struct Multiband {
    AudioEngine audio;
    ClientMultiband& dsp{*audio.clientMultibandTx()};
    StripMultibandPanel page{&audio};
    MultibandView* view{page.findChild<MultibandView*>()};
    Multiband()
    {
        dsp.prepare(kRate);
        // Its own settings: the shipped ones may change.
        dsp.setCrossoversHz({250.0f, 900.0f, 2400.0f});
        for (int b = 0; b < ClientMultiband::kBands; ++b) {
            dsp.setBand(b, {-26.0f, 2.0f, 20.0f, 200.0f, 2.0f, false});
        }
        dsp.setAmountPercent(50.0f);
        dsp.setEnabled(true);
        page.syncControlsFromEngine();
        view->setMotionPreference(Qt::MotionPreference::NoPreference);
        page.resize(500, 420);
    }
    QDoubleSpinBox* field(const QString& name) const { return called<QDoubleSpinBox>(page, name); }
    QPushButton* button(const QString& name) const { return called<QPushButton>(page, name); }
    void drag(QPointF from, QPointF to) const
    {
        QTest::mousePress(view, Qt::LeftButton, {}, from.toPoint());
        QTest::mouseMove(view, to.toPoint());
        QTest::mouseRelease(view, Qt::LeftButton, {}, to.toPoint());
    }
};

struct Cfc {
    AudioEngine audio;
    ClientCfc& dsp{*audio.clientCfcTx()};
    StripCfcPanel page{&audio};
    CfcView* view{page.findChild<CfcView*>()};
    Cfc()
    {
        dsp.prepare(kRate);
        // Its own settings: the shipped ones may change.
        dsp.setBands({{200.0f, 0.0f, 7.0f}, {1000.0f, 5.0f, 7.0f}, {2000.0f, 10.0f, 7.0f},
                      {3000.0f, 10.0f, 7.0f}, {4000.0f, 5.0f, 7.0f}});
        dsp.setPrecompDb(0.0f);
        dsp.setPostGainDb(0.0f);
        dsp.setPostEqEnabled(false);
        dsp.setFftSize(ClientCfc::kMinFftSize);
        dsp.setEnabled(true);
        page.syncControlsFromEngine();
        view->setMotionPreference(Qt::MotionPreference::NoPreference);
        page.resize(500, 420);
    }
    QPushButton* button(const QString& name) const { return called<QPushButton>(page, name); }
};

class TxShowcaseUiTest : public QObject {
    Q_OBJECT

private slots:
    void init();
    void aetherVoiceIsInTheChain();
    void theClassicLookIsUntouched();
    void theCompressorsControlsAreTheSame();
    void theTubesControlsAreTheSame();
    void theCompressorsCurveIsWhatTheAudioMeets_data();
    void theCompressorsCurveIsWhatTheAudioMeets();
    void theTubesCurveIsWhatTheAudioMeets_data();
    void theTubesCurveIsWhatTheAudioMeets();
    void theHarmonicsAreTheTubes();
    void aPictureMovesOnlyWithAudio();
    void theFirstSoundAfterASilenceShowsAtOnce_data();
    void theFirstSoundAfterASilenceShowsAtOnce();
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
    void theRibbonIsWhatHappensToTheVoice();
    void theBandsAreGrabbedInThePicture();
    void theEqsControlsAreTheSame();
    void heldPeaksStay();
    void theEqRestsAndCountsItsPaints();
    void theVoiceStillShowsWhileTheEqIsOff();
    void whatRisesIsWhatTheExciterAdds();
    void theExcitersControlsAreTheSame();
    void bodyAndClarityCanBeTunedInThePicture();
    void theExciterRestsAndSleeps();
    void theRoomFadesAsTheReverbDoes();
    void everySettingShapesTheRoom();
    void theReverbsControlsAreTheSame();
    void theReverbRestsAndSleeps();
    void goldIsWhatEachBandHoldsBack();
    void theMultibandsControlsAreTheSame();
    void aCrossoverTakesANumber();
    void theBridgeStillReachesEveryBand();
    void oneBandsSettingsAtATime();
    void crossoversAndThresholdsCanBeDragged();
    void soloIsUnmistakable();
    void theMultibandRestsAndSleeps();
    void theCfcShowsWhatComesOut();
    void theVoiceShowsFromEndToEnd();
    void theCfcsControlsAreTheSame();
    void bothCfcCurvesCanBeDragged();
    void theCfcRestsAndSleeps();
    void watchingChangesNoSample();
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
    AppSettings::instance().remove(QStringLiteral("StripPuduPanelGeometry"));
    AppSettings::instance().remove(QStringLiteral("StripReverbPanelGeometry"));
    AppSettings::instance().remove(QStringLiteral("ClientMultibandTx"));
    AppSettings::instance().remove(QStringLiteral("ClientCfcTx"));
}

void TxShowcaseUiTest::theClassicLookIsUntouched()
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

void TxShowcaseUiTest::theFirstSoundAfterASilenceShowsAtOnce_data()
{
    QTest::addColumn<QString>("stage");
    for (const char* stage : {"Tube", "EQ", "EQ, off", "Multiband", "CFC", "Compressor", "Exciter",
                              "Reverb", "Final Output"}) {
        QTest::newRow(stage) << QString::fromLatin1(stage);
    }
}

// The clock is the test's, the pace the view's own: between two looks at the
// stage pass as many ms as its timer was set to.
template <class Fixture>
void wakesAtOnce(Fixture& f, const std::function<void(float, int)>& feed)
{
    f.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&f.page));
    f.view->syncSettings();
    QTRY_VERIFY(f.view->isPolling());
    const auto* timer = f.view->template findChild<QTimer*>();
    QVERIFY(timer);
    qint64 now = 100000;
    const auto pass = [&](float level, int ms) {
        while (ms > 0) {
            const int step = std::min(ms, timer->interval());
            feed(level, step);
            now += step;
            ms -= step;
            f.view->frame(now);
        }
    };
    pass(0.5f, 500);
    QVERIFY(f.view->isAnimating());
    // The EQ's peaks fall by the real clock.
    for (int i = 0; i < 2000 && f.view->isAnimating(); ++i) {
        pass(0.0f, 33);
        QTest::qSleep(5);
    }
    pass(0.0f, 15000);
    QVERIFY(!f.view->isAnimating());
    const QImage rest = f.view->grab().toImage();

    // Quiet speech, -40 dB, that starts right after a look.
    int waited = 0;
    do {
        waited += timer->interval();
        pass(0.01f, timer->interval());
    } while (!f.view->isAnimating() && waited < 2000);
    const QImage first = f.view->grab().toImage();
    QVERIFY2(waited <= 60, qPrintable(QStringLiteral("after %1 ms").arg(waited)));
    int changed = 0;
    for (int y = 0; y < first.height(); ++y) {
        for (int x = 0; x < first.width(); ++x) {
            const QColor a = first.pixelColor(x, y);
            const QColor b = rest.pixelColor(x, y);
            changed += std::abs(a.red() - b.red()) + std::abs(a.green() - b.green())
                    + std::abs(a.blue() - b.blue()) > 30;
        }
    }
    QVERIFY2(changed > 40, qPrintable(QStringLiteral("%1 pixels").arg(changed)));

}

void TxShowcaseUiTest::theFirstSoundAfterASilenceShowsAtOnce()
{
    QFETCH(QString, stage);
    const auto through = [](auto& f) {
        wakesAtOnce(f, [&f](float level, int ms) { play(f.dsp, level, ms); });
    };
    if (stage == QLatin1String("Tube")) {
        Tube f;
        through(f);
    } else if (stage == QLatin1String("EQ")) {
        Eq f;
        through(f);
    } else if (stage == QLatin1String("EQ, off")) {
        Eq f;
        f.dsp.setEnabled(false);
        f.view->setRunning(false);
        std::vector<float> recent(ClientEqFftAnalyzer::kFftSize, 0.0f);
        int at = 0;
        wakesAtOnce(f, [&](float level, int ms) {
            // The page offers what the chain's tap last heard.
            for (int i = 0; i < kRate / 1000 * ms; ++i, ++at) {
                recent.erase(recent.begin());
                recent.push_back(level * static_cast<float>(
                    std::sin(2.0 * std::numbers::pi * 700.0 * at / kRate)));
            }
            f.view->offerVoice(recent, f.dsp.sampleRate());
        });
    } else if (stage == QLatin1String("Multiband")) {
        Multiband f;
        through(f);
    } else if (stage == QLatin1String("CFC")) {
        Cfc f;
        through(f);
    } else if (stage == QLatin1String("Compressor")) {
        Comp f;
        through(f);
    } else if (stage == QLatin1String("Exciter")) {
        Exciter f;
        through(f);
    } else if (stage == QLatin1String("Reverb")) {
        Reverb f;
        through(f);
    } else {
        Output f;
        through(f);
    }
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
        play(c.dsp, 0.0025f, 60);
        c.view->frame(967);   // from rest, a picture starts where the voice is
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
        // Right-clicking again raises the same editor; closing it allows a new one.
        const auto editors = [&] { return o.page.findChildren<QDialog*>().size(); };
        const auto before = editors();
        emit b->customContextMenuRequested({});
        QPointer<QDialog> first = o.page.findChild<QDialog*>();
        QVERIFY(first);
        first->showMinimized();
        QTRY_VERIFY(first && first->isMinimized());
        emit b->customContextMenuRequested({});
        QCOMPARE(editors(), before + 1);
        QTRY_VERIFY(first && first->isVisible() && !first->isMinimized());
        for (QDialog* editor : o.page.findChildren<QDialog*>()) {
            editor->close();
        }
        QTRY_COMPARE(editors(), 0);
        emit b->customContextMenuRequested({});
        QCOMPARE(editors(), 1);
        o.page.findChild<QDialog*>()->close();
        QTRY_COMPARE(editors(), 0);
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

void TxShowcaseUiTest::theRibbonIsWhatHappensToTheVoice()
{
    // Tones in, and the gap between the two spectra is the ribbon's height.
    Eq e;
    e.band(2, 300.0f, -9.0f);
    e.band(6, 2500.0f, 8.0f);
    e.page.refreshFromEngine();
    qint64 now = 1000;
    double phase[3]{};
    const double tones[] = {304.6875, 984.375, 2507.8125};   // on bins at 48 kHz
    for (int i = 0; i < 60; ++i) {
        std::vector<float> block(1584 * 2);
        for (std::size_t f = 0; f < 1584; ++f) {
            double sum = 0.0;
            for (int t = 0; t < 3; ++t) {
                sum += 0.1 * std::sin(phase[t]);
                phase[t] += 2.0 * std::numbers::pi * tones[t] / kRate;
            }
            block[f * 2] = block[f * 2 + 1] = static_cast<float>(sum);
        }
        e.dsp.process(block.data(), 1584, 2);
        e.view->frame(now += StageView::kFrameMs);
    }
    for (const double tone : tones) {
        const auto hz = static_cast<float>(tone);
        QVERIFY2(std::abs(e.view->voiceInDb(hz) + 26.0f) < 1.0f,
                 qPrintable(QString::number(static_cast<double>(e.view->voiceInDb(hz)))));
        const float gap = e.view->voiceOutDb(hz) - e.view->voiceInDb(hz);
        QVERIFY2(std::abs(gap - e.view->ribbonDb(hz)) < 0.3f,
                 qPrintable(QStringLiteral("%1 Hz %2 %3").arg(tone).arg(gap)
                                .arg(e.view->ribbonDb(hz))));
    }
    QVERIFY(e.view->ribbonDb(300.0f) < -8.0f);
    QVERIFY(e.view->ribbonDb(2500.0f) > 7.0f);
    const QString said = e.view->spokenState();
    QVERIFY2(said.contains(QStringLiteral("Boosts up to 7.8 dB at 2.5 kHz"))
             && said.contains(QStringLiteral("dB at 300 Hz")), qPrintable(said));
}

void TxShowcaseUiTest::theBandsAreGrabbedInThePicture()
{
    Eq e;
    e.page.setTxFilterCutoffs(100, 3000);
    QVERIFY(e.canvas->isVisible());
    // It lies on the plot it is drawn in, edge to edge.
    QCOMPARE(e.canvas->geometry(), QRect(0, StageView::kTopInset, e.view->width(),
                                         e.view->height() - StageView::kTopInset));
    QCOMPARE(e.page.childAt(e.canvas->mapTo(&e.page, QPoint(50, 50))), e.canvas);

    // Band 5 sits at 800 Hz and is off until it is touched.
    QVERIFY(!e.dsp.band(4).enabled);
    QTest::mousePress(e.canvas, Qt::LeftButton, {}, e.at(800, 0));
    QTest::mouseMove(e.canvas, e.at(1000, 9));
    QTest::mouseRelease(e.canvas, Qt::LeftButton, {}, e.at(1000, 9));
    QVERIFY(e.dsp.band(4).enabled);
    QVERIFY(std::abs(e.dsp.band(4).gainDb - 9.0f) < 0.3f);
    QVERIFY(std::abs(e.dsp.band(4).freqHz - 1000.0f) < 30.0f);
    e.view->syncSettings();
    QVERIFY(e.view->ribbonDb(1000.0f) > 8.0f);
    // The field under it says the same. Fields it replaced are still going.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    const auto* field = [&]() -> const QLineEdit* {
        for (const auto* edit : e.page.findChildren<QLineEdit*>()) {
            if (edit->accessibleName() == QStringLiteral("Band 5 gain")) {
                return edit;
            }
        }
        return nullptr;
    }();
    QVERIFY(field && std::abs(field->text().remove(QStringLiteral(" dB")).toDouble() - 9.0) < 0.3);

    // Shift-drag is Q.
    const float q = e.dsp.band(4).q;
    const QPoint node = e.at(static_cast<double>(e.dsp.band(4).freqHz),
                             static_cast<double>(e.dsp.band(4).gainDb));
    QTest::mousePress(e.canvas, Qt::LeftButton, Qt::ShiftModifier, node);
    QTest::mouseMove(e.canvas, node - QPoint(0, 20));
    QTest::mouseRelease(e.canvas, Qt::LeftButton, Qt::ShiftModifier, node - QPoint(0, 20));
    QVERIFY(e.dsp.band(4).q > q * 1.2f);

    // The filter's edge asks the radio.
    QSignalSpy asked(&e.page, &StripEqPanel::cutoffsDragRequested);
    QTest::mousePress(e.canvas, Qt::LeftButton, {}, QPoint(e.at(3000, 0).x() + 1, 10));
    QTest::mouseMove(e.canvas, QPoint(e.at(2700, 0).x(), 10));
    QTest::mouseRelease(e.canvas, Qt::LeftButton, {}, QPoint(e.at(2700, 0).x(), 10));
    QVERIFY(!asked.isEmpty());
    QCOMPARE(asked.last().at(1).toInt(), 100);
    QVERIFY(std::abs(asked.last().at(2).toInt() - 2700) < 60);
}

void TxShowcaseUiTest::theEqsControlsAreTheSame()
{
    Eq light;
    AudioEngine audio;
    StripEqPanel classic(&audio);
    classic.showForPath(ClientEqApplet::Path::Tx);
    QVERIFY(!classic.findChild<EqView*>());
    const auto describe = [](const StripEqPanel& page) {
        QStringList all;
        for (const auto* combo : page.findChildren<QComboBox*>()) {
            QStringList items;
            for (int i = 0; i < combo->count(); ++i) {
                items << combo->itemText(i);
            }
            all << items.join(QLatin1Char('|')) + combo->toolTip();
        }
        for (const auto* button : page.findChildren<QPushButton*>()) {
            all << button->text() + button->toolTip() + QString::number(button->isCheckable());
        }
        for (const auto* edit : page.findChildren<QLineEdit*>()) {
            all << edit->accessibleName() + QString::number(edit->focusPolicy());
        }
        for (const auto* canvas : page.findChildren<ClientEqEditorCanvas*>()) {
            all << canvas->objectName() + QLatin1String(canvas->metaObject()->className());
        }
        all.sort();
        return all;
    };
    QCOMPARE(describe(light.page), describe(classic));
    // Typing and the output gain still reach the EQ.
    for (auto* edit : light.page.findChildren<QLineEdit*>()) {
        if (edit->accessibleName() == QStringLiteral("Band 3 gain")) {
            edit->setText(QStringLiteral("-4.5"));
            emit edit->returnPressed();
        }
    }
    QCOMPARE(light.dsp.band(2).gainDb, -4.5f);
    auto* fader = light.page.findChild<ClientEqOutputFader*>();
    light.page.grab();
    QTest::mouseClick(fader, Qt::LeftButton, {}, {fader->width() / 3, fader->height() / 2});
    QVERIFY(light.dsp.masterGain() < 0.5f);
}

void TxShowcaseUiTest::heldPeaksStay()
{
    Eq e;
    QPushButton* hold = nullptr;
    for (auto* b : e.page.findChildren<QPushButton*>()) {
        if (b->text() == QStringLiteral("Peak Hold")) {
            hold = b;
        }
    }
    QVERIFY(hold);
    qint64 now = 1000;
    const auto run = [&](float peak, int frames) {
        for (int i = 0; i < frames; ++i) {
            play(e.dsp, peak, 33, 1000.0);
            e.view->frame(now += StageView::kFrameMs);
        }
    };
    const auto rest = [&] {
        run(0.0f, 300);
        return e.view->grab().toImage();
    };
    const QImage empty = rest();
    run(0.5f, 20);
    hold->setChecked(true);
    run(0.5f, 5);
    const QImage held = rest();
    QVERIFY(held != empty);
    QTest::qWait(100);
    QCOMPARE(rest(), held);
    // Released, they fall as soon as there is audio again.
    hold->setChecked(false);
    run(0.01f, 5);
    QVERIFY(rest() != held);
}

void TxShowcaseUiTest::theEqRestsAndCountsItsPaints()
{
    Eq e;
    QTRY_VERIFY((play(e.dsp, 0.3f, 33), e.view->isAnimating()));
    e.canvas->eqstatsSnapshot(true);
    QTRY_VERIFY((play(e.dsp, 0.3f, 33),
                 e.canvas->eqstatsSnapshot(false).value(QStringLiteral("paintCount")).toInt() > 3));
    QVERIFY(e.canvas->eqstatsSnapshot(false).value(QStringLiteral("fftUpdateCount")).toInt() > 3);
    // The audio stops: the picture does too.
    QTRY_VERIFY(!e.view->isAnimating());
    QTest::qWait(400);
    e.canvas->eqstatsSnapshot(true);
    QTest::qWait(300);
    QCOMPARE(e.canvas->eqstatsSnapshot(false).value(QStringLiteral("paintCount")).toInt(), 0);
    e.dsp.setEnabled(false);
    QTRY_VERIFY(!e.view->isRunning());
    QTest::qWait(300);
    QVERIFY(!e.view->isAnimating());
    QCOMPARE(e.view->spokenState(), QStringLiteral("EQ off"));
    e.dsp.setEnabled(true);
    QTRY_VERIFY(e.view->isRunning());
    e.page.hide();
    QVERIFY(!e.view->isPolling());
}

void TxShowcaseUiTest::theVoiceStillShowsWhileTheEqIsOff()
{
    // Through the whole transmit chain, which skips an EQ that is off.
    Eq e;
    TxVoiceProcessor& chain = AudioEngineRatesTestAccess::chain(e.audio);
    chain.prepare(kRate, 4096);
    e.band(4, 1000.0f, 12.0f);
    e.dsp.setEnabled(false);
    QTRY_VERIFY(!e.view->isRunning());
    const QImage resting = e.view->grab().toImage();
    double phase = 0.0;
    const auto speak = [&] {
        QByteArray block(1584 * 4, 0);
        auto* samples = reinterpret_cast<qint16*>(block.data());
        for (int i = 0; i < 1584; ++i) {
            samples[2 * i] = samples[2 * i + 1] = static_cast<qint16>(6000.0 * std::sin(phase));
            // Not in step with the blocks: a repeating one reads as stalled.
            phase += 2.0 * std::numbers::pi * 1013.0 / kRate;
        }
        chain.processCapturedInt16(block);
    };
    QTRY_VERIFY((speak(), QTest::qWait(20), e.view->isAnimating() && e.view->voiceOutDb(1000.0f) > -25.0f));
    // The voice as it is: 6000 of 32768 is -14.7 dB, without the EQ's 12.
    for (int i = 0; i < 20; ++i) {
        speak();
        QTest::qWait(33);
    }
    const float shown = e.view->voiceOutDb(1000.0f) + ClientEqFftAnalyzer().coherentGainCorrectionDb();
    QVERIFY2(std::abs(shown + 14.7f) < 1.5f, qPrintable(QString::number(shown)));
    QVERIFY(e.view->voiceOutDb(4000.0f) < -60.0f);
    QCOMPARE(e.view->spokenState(), QStringLiteral("EQ off. Voice at -18 dB"));
    // In the resting colors: nothing in the picture is lit.
    const QImage talking = e.view->grab().toImage();
    QVERIFY(talking != resting);
    const auto vivid = [](const QImage& image) {
        int most = 0;
        for (int y = 0; y < image.height() - ClientEqCurveWidget::kAudioBandStripPx; ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const QColor color = image.pixelColor(x, y);
                most = std::max(most, std::max({color.red(), color.green(), color.blue()})
                                          - std::min({color.red(), color.green(), color.blue()}));
            }
        }
        return most;
    };
    QVERIFY2(vivid(talking) <= vivid(resting) + 8,
             qPrintable(QStringLiteral("%1 %2").arg(vivid(talking)).arg(vivid(resting))));

    // It rests in silence, sleeps when hidden, and gives way to the EQ's own.
    QTRY_VERIFY(!e.view->isAnimating());
    QCOMPARE(e.view->spokenState(), QStringLiteral("EQ off"));
    e.page.hide();
    QVERIFY(!e.view->isPolling());
    e.page.show();
    e.dsp.setEnabled(true);
    QTRY_VERIFY((speak(), QTest::qWait(20), e.view->voiceOutDb(1000.0f) > e.view->voiceInDb(1000.0f) + 9.0f));
}

void TxShowcaseUiTest::whatRisesIsWhatTheExciterAdds()
{
    // Two tones, one in each band; what is added is measured here on what
    // went in and what came out.
    Exciter e;
    e.dsp.setMode(ClientPudu::Mode::Aphex);
    e.dsp.setPooDriveDb(6.0f);
    e.dsp.setPooTuneHz(120.0f);
    e.dsp.setPooMix(0.4f);
    e.dsp.setDooTuneHz(2000.0f);
    e.dsp.setDooHarmonicsDb(18.0f);
    e.dsp.setDooMix(0.1f);
    qint64 now = 1000;
    double low = 0.0;
    double high = 0.0;
    double voice = 0.0;
    double added = 0.0;
    for (int i = 0; i < 120; ++i) {
        std::vector<float> block(1584 * 2);
        for (std::size_t f = 0; f < 1584; ++f) {
            block[f * 2] = block[f * 2 + 1] =
                static_cast<float>(0.2 * std::sin(low) + 0.1 * std::sin(high));
            low += 2.0 * std::numbers::pi * 100.0 / kRate;
            high += 2.0 * std::numbers::pi * 3000.0 / kRate;
        }
        const std::vector<float> dry = block;
        e.dsp.process(block.data(), 1584, 2);
        if (i > 60) {
            for (std::size_t f = 0; f < block.size(); ++f) {
                voice += static_cast<double>(dry[f]) * static_cast<double>(dry[f]);
                const double wet = static_cast<double>(block[f]) - static_cast<double>(dry[f]);
                added += wet * wet;
            }
        }
        e.view->frame(now += StageView::kFrameMs);
    }
    const double percent = 100.0 * std::sqrt(added / voice);
    QVERIFY2(percent > 10.0 && std::abs(static_cast<double>(e.view->addedPercent()) - percent) < 1.5,
             qPrintable(QStringLiteral("%1 %2").arg(percent).arg(e.view->addedPercent())));
    QCOMPARE(e.view->spokenState(), QStringLiteral("Adds %1 % to your voice: body %2 %, clarity %3 %")
             .arg(qRound(e.view->addedPercent())).arg(qRound(e.view->bodyPercent()))
             .arg(qRound(e.view->clarityPercent())));
    // The voice has two tones; the exciter adds their harmonics, and nothing
    // in between where neither band works.
    QVERIFY(e.view->voiceDb(3000.0) > -30.0f);
    QVERIFY(e.view->voiceDb(6000.0) < -60.0f);
    QVERIFY(e.view->addedDb(6000.0) > -55.0f);
    QVERIFY(e.view->addedDb(100.0) > -40.0f);
    QVERIFY(e.view->addedDb(700.0) < -55.0f);

    // Each band's share goes with its Mix.
    e.dsp.setDooMix(0.0f);
    for (int i = 0; i < 60; ++i) {
        play(e.dsp, 0.2f, 33, 100.0);
        e.view->frame(now += StageView::kFrameMs);
    }
    QVERIFY(e.view->clarityPercent() < 0.5f);
    QVERIFY(std::abs(e.view->bodyPercent() - e.view->addedPercent()) < 0.5f);
    QVERIFY(e.view->bodyPercent() > 5.0f);
}

void TxShowcaseUiTest::theExcitersControlsAreTheSame()
{
    Exciter light;
    AudioEngine audio;
    StripPuduPanel classic(&audio);
    classic.showForTx();
    QVERIFY(!classic.findChild<ExciterView*>());
    const auto describe = [](const StripPuduPanel& page) {
        QStringList all;
        for (const auto* button : page.findChildren<QPushButton*>()) {
            all << button->text() + button->toolTip() + QString::number(button->isCheckable());
        }
        for (auto* knob : page.findChildren<ClientCompKnob*>()) {
            auto* a = QAccessible::queryAccessibleInterface(knob);
            all << a->text(QAccessible::Name) + a->valueInterface()->minimumValue().toString()
                    + a->valueInterface()->maximumValue().toString()
                    + QString::number(knob->focusPolicy());
        }
        return all;
    };
    QCOMPARE(describe(light.page), describe(classic));
    QCOMPARE(describe(light.page).size(), 8);

    struct Knob {
        const char* name;
        float least;
        float most;
        float normal;
        float (ClientPudu::*get)() const noexcept;
    };
    const Knob knobs[] = {
        {"Body drive", 0.0f, 24.0f, 6.0f, &ClientPudu::pooDriveDb},
        {"Body tune", 50.0f, 160.0f, 100.0f, &ClientPudu::pooTuneHz},
        {"Body mix", 0.0f, 1.0f, 0.3f, &ClientPudu::pooMix},
        {"Clarity tune", 1000.0f, 10000.0f, 5000.0f, &ClientPudu::dooTuneHz},
        {"Clarity air", 0.0f, 24.0f, 6.0f, &ClientPudu::dooHarmonicsDb},
        {"Clarity mix", 0.0f, 1.0f, 0.3f, &ClientPudu::dooMix},
    };
    for (const Knob& k : knobs) {
        ClientCompKnob* knob = knobNamed(light.page, QLatin1String(k.name));
        QVERIFY2(knob, k.name);
        QTest::keyClick(knob, Qt::Key_End);
        QVERIFY2(std::abs((light.dsp.*k.get)() - k.most) < 1e-4f * k.most, k.name);
        QTest::keyClick(knob, Qt::Key_Home);
        QVERIFY2(std::abs((light.dsp.*k.get)() - k.least) < 1e-3f + 1e-4f * k.least, k.name);
        QTest::mouseDClick(knob, Qt::LeftButton);
        QVERIFY2(std::abs((light.dsp.*k.get)() - k.normal) < 1e-3f * k.normal, k.name);
    }
    for (auto* button : light.page.findChildren<QPushButton*>()) {
        button->click();
        QCOMPARE(light.dsp.mode(), button->text() == QStringLiteral("Odd")
                 ? ClientPudu::Mode::Behringer : ClientPudu::Mode::Aphex);
    }
}

void TxShowcaseUiTest::bodyAndClarityCanBeTunedInThePicture()
{
    Exciter e;
    e.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&e.page));
    const auto drag = [&](double from, double to) {
        const int y = e.view->height() / 2;
        QTest::mousePress(e.view, Qt::LeftButton, {}, {qRound(e.view->xFor(from)), y});
        QTest::mouseMove(e.view, {qRound(e.view->xFor(to)), y});
        QTest::mouseRelease(e.view, Qt::LeftButton, {}, {qRound(e.view->xFor(to)), y});
    };
    drag(static_cast<double>(e.dsp.pooTuneHz()), 70.0);
    QVERIFY(std::abs(e.dsp.pooTuneHz() - 70.0f) < 2.0f);
    drag(static_cast<double>(e.dsp.dooTuneHz()), 2000.0);
    QVERIFY(std::abs(e.dsp.dooTuneHz() - 2000.0f) < 40.0f);
    // The knob goes along, and the range is the knob's.
    const auto* a = QAccessible::queryAccessibleInterface(knobNamed(e.page, QStringLiteral("Clarity tune")));
    QVERIFY(std::abs(const_cast<QAccessibleInterface*>(a)->valueInterface()->currentValue().toFloat()
                     - e.dsp.dooTuneHz()) < 60.0f);
    drag(2000.0, 300.0);
    QCOMPARE(e.dsp.dooTuneHz(), 1000.0f);
    // Away from the marks, nothing.
    drag(400.0, 600.0);
    QCOMPARE(e.dsp.dooTuneHz(), 1000.0f);
    QVERIFY(std::abs(e.dsp.pooTuneHz() - 70.0f) < 2.0f);
}

void TxShowcaseUiTest::theExciterRestsAndSleeps()
{
    Exciter e;
    e.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&e.page));
    QTRY_VERIFY((play(e.dsp, 0.3f, 33), e.view->isAnimating()));
    QTRY_VERIFY(!e.view->isAnimating());
    QCOMPARE(e.view->spokenState(), QStringLiteral("No audio"));
    e.dsp.setEnabled(false);
    QTRY_VERIFY(!e.view->isPolling());
    QCOMPARE(e.view->spokenState(), QStringLiteral("Exciter off"));
    e.dsp.setEnabled(true);
    QTRY_VERIFY(e.view->isPolling());
    e.page.hide();
    QVERIFY(!e.view->isPolling());
    for (const auto* timer : e.page.findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) {
        QVERIFY(!timer->isActive());
    }
}

void TxShowcaseUiTest::theRoomFadesAsTheReverbDoes()
{
    Reverb r;
    r.dsp.setDecayS(1.5f);
    r.dsp.setDamping(0.0f);
    r.dsp.setPreDelayMs(20.0f);
    r.dsp.setMix(0.5f);
    r.view->syncSettings();
    qint64 now = 1000;
    quint32 seed = 1;
    const auto run = [&](float amplitude, int frames) {
        for (int i = 0; i < frames; ++i) {
            // Noise: a tone would beat in the reverb instead of fading evenly.
            std::vector<float> block(1584 * 2);
            for (std::size_t f = 0; f < 1584; ++f) {
                seed = seed * 1664525u + 1013904223u;
                block[f * 2] = block[f * 2 + 1] =
                    amplitude * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
            }
            r.dsp.process(block.data(), 1584, 2);
            r.view->frame(now += StageView::kFrameMs);
        }
    };
    run(0.3f, 200);
    ReverbLive live;
    QVERIFY(r.dsp.readLive(live));
    // The reverb's level over the last 320 ms.
    const auto ringing = [&] {
        double power = 0.0;
        for (const ReverbLive::Hop& hop : live.recent) {
            power += std::pow(10.0, static_cast<double>(hop.reverbDb) / 10.0);
        }
        return 10.0 * std::log10(power);
    };
    double voice = 0.0;
    double reverb = 0.0;
    for (const ReverbLive::Hop& hop : live.recent) {
        voice += std::pow(10.0, static_cast<double>(hop.voiceDb) / 10.0);
        reverb += std::pow(10.0, static_cast<double>(hop.reverbDb) / 10.0);
    }
    const double percent = 100.0 * std::sqrt(reverb / voice);
    QVERIFY2(std::abs(static_cast<double>(r.view->reverbPercent()) - percent) < 0.05 * percent,
             qPrintable(QStringLiteral("%1 %2").arg(percent).arg(r.view->reverbPercent())));
    const float held = r.view->reverbPercent();

    // Silence: the light moves into the depth, and loses what the reverb does.
    const auto loudest = [&] {
        double most = -200.0;
        double at = 0.0;
        for (const double t : r.view->walls()) {
            if (r.view->ringingDb(t) > most) {
                most = r.view->ringingDb(t);
                at = t;
            }
        }
        return std::pair{most, at};
    };
    run(0.0f, 9);
    QVERIFY(r.dsp.readLive(live));
    const double heardThen = ringing();
    const auto seenThen = loudest();
    run(0.0f, 15);
    QVERIFY(r.dsp.readLive(live));
    const double heard = heardThen - ringing();
    const double seen = seenThen.first - loudest().first;
    QVERIFY2(heard > 15.0 && std::abs(heard - seen) < 3.0,
             qPrintable(QStringLiteral("%1 %2").arg(heard).arg(seen)));
    QVERIFY(std::abs(loudest().second - seenThen.second - 15 * 0.033) < 0.06);
    QVERIFY(r.view->ringingDb(0.1) < -100.0);
    // The number is the voice's: a pause leaves it alone.
    QCOMPARE(r.view->reverbPercent(), held);
}

void TxShowcaseUiTest::everySettingShapesTheRoom()
{
    Reverb r;
    r.dsp.setSize(0.0f);
    r.dsp.setPreDelayMs(0.0f);
    r.dsp.setDecayS(1.0f);
    r.page.syncControlsFromEngine();
    const double near = r.view->walls().front();
    const double pitch = r.view->walls()[1] - near;
    const double end = r.view->walls().back();
    QVERIFY(std::abs(near * 1000.0 - static_cast<double>(r.dsp.firstEchoMs())) < 0.01);
    QVERIFY(std::abs(pitch * 1000.0 - static_cast<double>(r.dsp.echoSpacingMs())) < 0.01);
    QVERIFY(end > 0.7 && end <= 1.0 + near);

    QTest::keyClick(knobNamed(r.page, QStringLiteral("Size")), Qt::Key_End);
    QVERIFY(std::abs((r.view->walls()[1] - r.view->walls()[0]) / pitch - 2.0) < 0.01);
    QTest::keyClick(knobNamed(r.page, QStringLiteral("Pre-delay")), Qt::Key_End);
    QVERIFY(std::abs(r.view->walls().front() - 2.0 * near - 0.1) < 0.001);
    QTest::keyClick(knobNamed(r.page, QStringLiteral("Decay")), Qt::Key_End);
    QVERIFY(r.view->walls().back() > 2.0);

    play(r.dsp, 0.3f, 300, 300.0);
    r.view->frame(1000);
    const double before = r.view->ringingDb(0.15);
    QTest::keyClick(knobNamed(r.page, QStringLiteral("Mix")), Qt::Key_End);
    QVERIFY(r.view->ringingDb(0.15) > before + 10.0);

    const auto picture = [&] { return r.view->grab().toImage(); };
    knobNamed(r.page, QStringLiteral("Damping"))->setFocus();
    QTest::keyClick(knobNamed(r.page, QStringLiteral("Damping")), Qt::Key_Home);
    const QImage bright = picture();
    QTest::keyClick(knobNamed(r.page, QStringLiteral("Damping")), Qt::Key_End);
    QVERIFY(picture() != bright);
}

void TxShowcaseUiTest::theReverbsControlsAreTheSame()
{
    Reverb r;
    struct Knob {
        const char* name;
        float least;
        float most;
        float normal;
        float (ClientReverb::*get)() const noexcept;
    };
    const Knob knobs[] = {
        {"Size", 0.0f, 1.0f, 0.5f, &ClientReverb::size},
        {"Decay", 0.3f, 5.0f, 1.2f, &ClientReverb::decayS},
        {"Damping", 0.0f, 1.0f, 0.5f, &ClientReverb::damping},
        {"Pre-delay", 0.0f, 100.0f, 20.0f, &ClientReverb::preDelayMs},
        {"Mix", 0.0f, 1.0f, 0.15f, &ClientReverb::mix},
    };
    for (const Knob& k : knobs) {
        ClientCompKnob* knob = knobNamed(r.page, QLatin1String(k.name));
        QVERIFY2(knob, k.name);
        QVERIFY(knob->focusPolicy() & Qt::TabFocus);
        QTest::keyClick(knob, Qt::Key_End);
        QCOMPARE((r.dsp.*k.get)(), k.most);
        QTest::keyClick(knob, Qt::Key_Home);
        QCOMPARE((r.dsp.*k.get)(), k.least);
        QTest::mouseDClick(knob, Qt::LeftButton);
        QVERIFY2(std::abs((r.dsp.*k.get)() - k.normal) < 1e-3f, k.name);
    }
    QCOMPARE(r.page.findChildren<ClientCompKnob*>().size(), 5);
}

void TxShowcaseUiTest::theReverbRestsAndSleeps()
{
    Reverb r;
    r.dsp.setDecayS(0.3f);
    r.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&r.page));
    QTRY_VERIFY((play(r.dsp, 0.3f, 33), r.view->isAnimating()));
    QTRY_VERIFY(!r.view->isAnimating());
    QCOMPARE(r.view->spokenState(), QStringLiteral("No audio"));
    r.dsp.setEnabled(false);
    QTRY_VERIFY(!r.view->isPolling());
    QCOMPARE(r.view->spokenState(), QStringLiteral("Reverb off"));
    r.dsp.setEnabled(true);
    QTRY_VERIFY(r.view->isPolling());
    r.page.hide();
    QVERIFY(!r.view->isPolling());
    for (const auto* timer : r.page.findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) {
        QVERIFY(!timer->isActive());
    }
}

// ── Multiband ───────────────────────────────────────────────────────────

void TxShowcaseUiTest::goldIsWhatEachBandHoldsBack()
{
    Multiband m;
    // Every band at one threshold, so that only what is in it differs, and a
    // makeup that must not count as holding back.
    for (int b = 0; b < MultibandView::kBands; ++b) {
        m.dsp.setBand(b, {-30.0f, 4.0f, 5.0f, 100.0f, 6.0f, false});
    }
    m.dsp.setAmountPercent(60.0f);
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    // 9 dB of gold reach halfway down.
    QVERIFY(std::abs(m.view->yForHeld(9.0) - 0.5 * (m.view->yForLevel(0.0) + m.view->yForLevel(-60.0)))
            < 1.0);
    qint64 now = 1000;
    for (const auto& [band, hz] : {std::pair{0, 120.0}, {1, 470.0}, {2, 1500.0}, {3, 4500.0}}) {
        m.dsp.reset();
        m.view->setRunning(false);
        m.view->setRunning(true);
        for (int i = 0; i < 45; ++i) {
            play(m.dsp, 0.4f, 33, hz);
            m.view->frame(now += 33);
        }
        const float expected = -0.6f * ClientMultiband::curveGainDb(m.view->voiceDb(band), -30.0f, 4.0f);
        QVERIFY(expected > 5.0f);
        QVERIFY2(std::abs(m.view->heldDb(band) - expected) < 0.4f,
                 qPrintable(QStringLiteral("band %1: %2 dB, not %3").arg(band)
                                .arg(m.view->heldDb(band)).arg(expected)));
        QVERIFY(std::abs(m.view->voiceDb(band) - static_cast<float>(toDb(0.4f))) < 2.5f);
        for (int other = 0; other < MultibandView::kBands; ++other) {
            QVERIFY(other == band || m.view->heldDb(other) < m.view->heldDb(band) - 3.0f);
        }
        const QRegularExpression said(MultibandView::bandName(band) + QStringLiteral(" ([0-9.]+) dB"));
        QVERIFY(std::abs(said.match(m.view->spokenState()).captured(1).toFloat() - expected) < 0.6f);
        // The meter beside it follows what comes out, output gain included.
        const auto out = [&](float gain) {
            m.dsp.setOutputDb(gain);
            for (int i = 0; i < 15; ++i) {
                play(m.dsp, 0.4f, 33, hz);
                m.view->frame(now += 33);
            }
            return m.view->outputDb();
        };
        const float loud = out(0.0f);
        QVERIFY2(loud < 0.0f && loud > -30.0f, qPrintable(QString::number(loud)));
        QVERIFY(std::abs(out(-9.0f) - (loud - 9.0f)) < 0.5f);
        out(0.0f);
        // The same in the page's own readout.
        const auto* readout = called<QLabel>(m.page, MultibandView::bandName(band)
                                                         + QStringLiteral(" reduction"));
        QVERIFY(readout);
        QVERIFY(readout->text().endsWith(QStringLiteral(" dB")));
        QVERIFY(std::abs(readout->text().chopped(3).toFloat() - expected) < 0.6f);
        // And on the screen: gold down to where it says, none below.
        const QImage shot = m.view->grab().toImage();
        const qreal dpr = shot.devicePixelRatio();
        const QRectF cell = m.view->cell(band);
        const auto warm = [&](double y) {
            const QColor at = shot.pixelColor((QPointF(cell.center().x(), y) * dpr).toPoint());
            return at.red() > at.blue() + 40;
        };
        const double edge = m.view->yForHeld(static_cast<double>(m.view->heldDb(band)));
        QVERIFY(warm(edge - 10.0));
        QVERIFY(!warm(edge + 10.0));
    }

    // The voice is what the band compares with its threshold. That is not its
    // peak: two tones together peak 3 dB over it.
    std::vector<float> both(2 * 1584);
    float peak = -120.0f;
    for (int block = 0; block < 30; ++block) {
        for (int i = 0; i < 1584; ++i) {
            const double t = 2.0 * std::numbers::pi * (block * 1584 + i) / kRate;
            both[static_cast<std::size_t>(2 * i)] = both[static_cast<std::size_t>(2 * i + 1)] =
                static_cast<float>(0.2 * (std::sin(410.0 * t) + std::sin(530.0 * t)));
        }
        m.dsp.process(both.data(), 1584, 2);
        m.view->frame(now += 33);
    }
    MultibandLive live;
    QVERIFY(m.dsp.readLive(live));
    for (const auto& hop : live.recent) {
        peak = std::max(peak, hop.bands[1].inputDb);
    }
    QVERIFY(peak - m.view->voiceDb(1) > 1.5f);
}

void TxShowcaseUiTest::theMultibandsControlsAreTheSame()
{
    Multiband m;
    QSignalSpy saved(&m.audio, &AudioEngine::clientMultibandStateChanged);
    using Mb = ClientMultiband;
    const auto turn = [&](const QString& name, float low, float high, float start, float typed,
                          const std::function<float()>& now) {
        auto* knob = knobNamed(m.page, name);
        QVERIFY2(knob, qPrintable(name));
        QVERIFY(std::abs(knob->value() - now()) < 1e-3f);
        const qsizetype saves = saved.size();
        QTest::keyClick(knob, Qt::Key_Home);
        QVERIFY2(std::abs(now() - low) < 1e-3f, qPrintable(name));
        QTest::keyClick(knob, Qt::Key_End);
        QVERIFY2(std::abs(now() - high) < 1e-3f * high + 1e-3f, qPrintable(name));
        QTest::mouseDClick(knob, Qt::LeftButton);
        QVERIFY2(std::abs(now() - start) < 1e-3f, qPrintable(name));
        auto* edit = knob->findChild<QLineEdit*>();
        edit->setText(QString::number(static_cast<double>(typed)));
        QTest::keyClick(edit, Qt::Key_Return);
        QVERIFY2(std::abs(now() - typed) < 1e-3f, qPrintable(name));
        QVERIFY(saved.size() >= saves + 4);
        // What a screen reader and the automation bridge set.
        auto* a11y = QAccessible::queryAccessibleInterface(knob);
        QVERIFY(a11y && a11y->valueInterface());
        a11y->valueInterface()->setCurrentValue(start);
        QVERIFY(std::abs(now() - start) < 1e-3f);
    };
    for (int b = 0; b < Mb::kBands; ++b) {
        const QString name = MultibandView::bandName(b);
        const Mb::Band start = Mb::defaultBand(b);
        turn(name + QStringLiteral(" threshold"), Mb::kMinThresholdDb, Mb::kMaxThresholdDb,
             start.thresholdDb, -33.0f, [&, b] { return m.dsp.band(b).thresholdDb; });
        turn(name + QStringLiteral(" ratio"), Mb::kMinRatio, Mb::kMaxRatio, start.ratio, 7.0f,
             [&, b] { return m.dsp.band(b).ratio; });
        turn(name + QStringLiteral(" attack"), Mb::kMinAttackMs, Mb::kMaxAttackMs, start.attackMs,
             17.0f, [&, b] { return m.dsp.band(b).attackMs; });
        turn(name + QStringLiteral(" release"), Mb::kMinReleaseMs, Mb::kMaxReleaseMs,
             start.releaseMs, 333.0f, [&, b] { return m.dsp.band(b).releaseMs; });
        turn(name + QStringLiteral(" makeup"), -Mb::kMaxMakeupDb, Mb::kMaxMakeupDb,
             start.makeupDb, -4.0f, [&, b] { return m.dsp.band(b).makeupDb; });
        // One knob leaves the others alone.
        const Mb::Band now = m.dsp.band(b);
        QVERIFY(std::abs(now.ratio - start.ratio) < 1e-3f && std::abs(now.attackMs - start.attackMs) < 1e-3f);
        m.button(name + QStringLiteral(" bypass"))->click();
        QVERIFY(m.dsp.band(b).bypass);
        m.button(name + QStringLiteral(" solo"))->click();
        QVERIFY(m.dsp.solo(b));
    }
    turn(QStringLiteral("Amount"), 0.0f, 100.0f, Mb::kDefaultAmountPercent, 7.0f,
         [&] { return m.dsp.amountPercent(); });

    // Amount is every band's, so it lies outside the line around the band's five:
    // that line starts left of every band button and never crosses Amount.
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    const auto* amount = knobNamed(m.page, QStringLiteral("Amount"));
    for (int b = 0; b < Mb::kBands; ++b) {
        const QString name = MultibandView::bandName(b);
        auto* pick = m.button(name + QStringLiteral(" band settings"));
        pick->click();
        const int middle = pick->mapTo(&m.page, pick->rect().center()).x();
        const auto* first = knobNamed(m.page, name + QStringLiteral(" threshold"));
        const auto* last = knobNamed(m.page, name + QStringLiteral(" makeup"));
        QVERIFY(first->x() < middle && middle < last->geometry().right());
        QVERIFY(last->geometry().right() < amount->x());
    }

    // The output gain, on the meter as the Compressor's makeup.
    auto* out = m.page.findChild<ClientCompMeter*>();
    auto* a11y = QAccessible::queryAccessibleInterface(out);
    QVERIFY(a11y && a11y->valueInterface());
    QCOMPARE(a11y->text(QAccessible::Name), QStringLiteral("Output"));
    a11y->valueInterface()->setCurrentValue(99.0);
    QCOMPARE(m.dsp.outputDb(), Mb::kMaxOutputDb);
    QCOMPARE(a11y->text(QAccessible::Value), QStringLiteral("+12.0 dB"));
    a11y->valueInterface()->setCurrentValue(-99.0);
    QCOMPARE(m.dsp.outputDb(), -Mb::kMaxOutputDb);
    QTest::keyClick(out, Qt::Key_Home);
    QCOMPARE(m.dsp.outputDb(), 0.0f);
    QTest::keyClick(out, Qt::Key_Up);
    QCOMPARE(m.dsp.outputDb(), 0.5f);
}

void TxShowcaseUiTest::aCrossoverTakesANumber()
{
    Multiband m;
    m.page.show();
    m.page.activateWindow();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    auto* mid = m.field(QStringLiteral("Low-mid / High-mid crossover"));
    QVERIFY(mid && mid->focusPolicy() & Qt::TabFocus);
    auto* edit = mid->findChild<QLineEdit*>();
    QCOMPARE(edit->text(), QStringLiteral("900 Hz"));
    QVERIFY(edit->cursor().shape() == Qt::PointingHandCursor);
    const auto typeIn = [&](const QString& text) {
        QTest::mouseClick(edit, Qt::LeftButton);
        QTest::keyClicks(mid, text);  // replaces what stood there
        QTest::keyClick(mid, Qt::Key_Return);
        return m.dsp.crossoverHz(1);
    };
    m.dsp.setCrossoverHz(2, 5000.0f);
    m.page.syncControlsFromEngine();
    for (const auto& [text, hz] : {std::pair{"700", 700.0f}, {"800 Hz", 800.0f}, {"1.2k", 1200.0f},
                                   {"1,4k", 1400.0f}, {"1.25 kHz", 1250.0f}}) {
        QCOMPARE(typeIn(QString::fromLatin1(text)), hz);
        mid->clearFocus();
    }
    QCOMPARE(edit->text(), QStringLiteral("1.25 kHz"));
    // Too far goes as far as it can, and shows it.
    QCOMPARE(typeIn(QStringLiteral("9000")), ClientMultiband::kMaxCrossoverHz[1]);
    QCOMPARE(edit->text(), QStringLiteral("2 kHz"));
    mid->clearFocus();
    // So does one that would run into its neighbor.
    m.dsp.setCrossoversHz({250.0f, 900.0f, 1500.0f});
    m.page.syncControlsFromEngine();
    QCOMPARE(m.dsp.crossoverHz(2), 1500.0f);
    const float nearest = typeIn(QStringLiteral("1800"));
    QVERIFY(std::abs(nearest - 1500.0f / ClientMultiband::kMinCrossoverRatio) < 1.0f);
    QCOMPARE(edit->text(), nearest < 1000.0f ? QStringLiteral("%1 Hz").arg(qRound(nearest))
                                             : QStringLiteral("1 kHz"));
    // The figure has room to be read and hit.
    QVERIFY(edit->width() > edit->fontMetrics().horizontalAdvance(QStringLiteral("2.75 kHz")));
    QVERIFY(edit->height() >= 16);
    mid->clearFocus();
    // Esc gives the old one back; nonsense changes nothing.
    const float before = m.dsp.crossoverHz(1);
    QTest::mouseClick(edit, Qt::LeftButton);
    QTest::keyClicks(mid, QStringLiteral("500"));
    QTest::keyClick(mid, Qt::Key_Escape);
    mid->clearFocus();
    QCOMPARE(m.dsp.crossoverHz(1), before);
    QCOMPARE(typeIn(QStringLiteral("k")), before);
    mid->clearFocus();
    QCOMPARE(m.dsp.crossoverHz(1), before);
    // What is being typed stays when something else is saved.
    QTest::mouseClick(edit, Qt::LeftButton);
    QTest::keyClicks(mid, QStringLiteral("5"));
    emit m.audio.clientMultibandStateChanged();
    QCOMPARE(edit->text(), QStringLiteral("5"));
    QTest::keyClick(mid, Qt::Key_Escape);
    mid->clearFocus();
    // The arrows step it by 10 Hz.
    mid->setFocus();
    QTest::keyClick(mid, Qt::Key_Down);
    QVERIFY(std::abs(m.dsp.crossoverHz(1) - (before - 10.0f)) < 1.0f);
    // A shortened figure that is only looked at stays what it is.
    m.dsp.setCrossoversHz({250.0f, 900.0f, 2404.0f});
    m.page.syncControlsFromEngine();
    auto* high = m.field(QStringLiteral("High-mid / High crossover"));
    high->setFocus();
    QTest::keyClick(high, Qt::Key_Return);
    high->clearFocus();
    QCOMPARE(m.dsp.crossoverHz(2), 2404.0f);
    // Lines at their closest: three figures, none on another.
    m.dsp.setCrossoversHz({500.0f, 1000.0f, 1500.0f});
    m.dsp.setCrossoverHz(0, 500.0f);
    m.page.resize(372, 330);
    m.page.syncControlsFromEngine();
    QCoreApplication::processEvents();
    const auto place = [&](const char* name) { return m.field(QString::fromLatin1(name))->geometry(); };
    QVERIFY(!place("Low / Low-mid crossover").intersects(mid->geometry()));
    QVERIFY(!mid->geometry().intersects(high->geometry()));
    QVERIFY(place("Low / Low-mid crossover").left() >= 0);
    QVERIFY(high->geometry().right() < high->parentWidget()->width());
}

// What a script reads and sets by name.
void TxShowcaseUiTest::theBridgeStillReachesEveryBand()
{
    Multiband m;
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    AutomationServer server;  // never started: no listener
    const auto set = [&](const char* name, const char* value) {
        return AutomationServerTestAccess::request(
                   server, QStringLiteral(R"({"cmd":"invoke","target":"%1","action":"setValue","value":"%2"})")
                               .arg(QLatin1String(name), QLatin1String(value)).toUtf8())
            .value(QStringLiteral("newValue")).toString();
    };
    QCOMPARE(set("Low threshold", "-31.5"), QStringLiteral("-31.5"));
    QCOMPARE(m.dsp.band(0).thresholdDb, -31.5f);
    m.button(QStringLiteral("High band settings"))->click();  // as before, a band is set while it is shown
    QCOMPARE(set("High release", "333"), QStringLiteral("333"));
    QCOMPARE(m.dsp.band(3).releaseMs, 333.0f);
    QCOMPARE(set("Output", "-4.5"), QStringLiteral("-4.5"));
    QCOMPARE(m.dsp.outputDb(), -4.5f);
    QCOMPARE(set("Low-mid / High-mid crossover", "1100"), QStringLiteral("1100"));
    QCOMPARE(m.dsp.crossoverHz(1), 1100.0f);
    const QJsonDocument tree(AutomationServerTestAccess::request(server, R"({"cmd":"dumpTree"})"));
    for (int b = 0; b < ClientMultiband::kBands; ++b) {
        const QString name = MultibandView::bandName(b) + QStringLiteral(" reduction");
        QVERIFY2(tree.toJson().contains(name.toUtf8()), qPrintable(name));
        QCOMPARE(called<QLabel>(m.page, name)->text(), QStringLiteral("0.0 dB"));
    }
}

void TxShowcaseUiTest::oneBandsSettingsAtATime()
{
    Multiband m;
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    const auto onlyShows = [&](int band) {
        for (int b = 0; b < MultibandView::kBands; ++b) {
            const QString name = MultibandView::bandName(b);
            if (knobNamed(m.page, name + QStringLiteral(" threshold"))->isVisible() != (b == band)
                || m.button(name + QStringLiteral(" solo"))->isVisible() != (b == band)
                || m.button(name + QStringLiteral(" band settings"))->isChecked() != (b == band)) {
                return false;
            }
        }
        return m.view->selectedBand() == band;
    };
    QVERIFY(onlyShows(0));
    m.button(QStringLiteral("High band settings"))->click();
    QVERIFY(onlyShows(3));
    const QRectF cell = m.view->cell(1);
    QTest::mouseClick(m.view, Qt::LeftButton, {}, QPointF(cell.center().x(), cell.bottom() - 4.0).toPoint());
    QVERIFY(onlyShows(1));
    // By keyboard, from the chosen band to the next.
    auto* chosen = m.button(QStringLiteral("Low-mid band settings"));
    chosen->setFocus();
    QTest::keyClick(chosen, Qt::Key_Right);
    QVERIFY(onlyShows(2));
    // A knob keeps the keyboard when the picture changes the band.
    knobNamed(m.page, QStringLiteral("High-mid release"))->setFocus();
    const QRectF low = m.view->cell(0);
    QTest::mouseClick(m.view, Qt::LeftButton, {}, QPointF(low.center().x(), low.bottom() - 4.0).toPoint());
    QCOMPARE(m.page.focusWidget(), knobNamed(m.page, QStringLiteral("Low release")));
}

void TxShowcaseUiTest::crossoversAndThresholdsCanBeDragged()
{
    Multiband m;
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    QSignalSpy saved(&m.audio, &AudioEngine::clientMultibandStateChanged);
    const double y = m.view->cell(0).bottom() - 10.0;
    const double before = static_cast<double>(m.dsp.crossoverHz(1));
    // Taken a little beside the line, it does not jump there.
    m.drag({m.view->crossoverX(1) + 5.0, y}, {m.view->crossoverX(1) + 5.0, y});
    QVERIFY(std::abs(static_cast<double>(m.dsp.crossoverHz(1)) - before) < 15.0);
    m.drag({m.view->crossoverX(1), y}, {m.view->crossoverX(1) + 40.0, y});
    QVERIFY(m.dsp.crossoverHz(1) > 1200.0f);
    QCOMPARE(m.field(QStringLiteral("Low-mid / High-mid crossover"))->value(),
             static_cast<double>(m.dsp.crossoverHz(1)));
    QVERIFY(!saved.isEmpty());
    // The neighbors stop it, and the line stands where the stage has it.
    m.drag({m.view->crossoverX(1), y}, {m.view->width() - 5.0, y});
    QVERIFY(m.dsp.crossoverHz(1) * ClientMultiband::kMinCrossoverRatio <= m.dsp.crossoverHz(2) + 1.0f);
    QVERIFY(m.view->crossoverX(1) < m.view->crossoverX(2) - 10.0);

    const double x = m.view->cell(0).center().x();
    const auto line = [&] { return m.view->yForLevel(static_cast<double>(m.dsp.band(0).thresholdDb)); };
    m.drag({x, line()}, {x, m.view->yForLevel(-40.0)});
    QVERIFY(std::abs(m.dsp.band(0).thresholdDb + 40.0f) <= 1.0f);
    QCOMPARE(knobNamed(m.page, QStringLiteral("Low threshold"))->value(), m.dsp.band(0).thresholdDb);
    m.drag({x, line()}, {x, 2000.0});
    QCOMPARE(m.dsp.band(0).thresholdDb, ClientMultiband::kMinThresholdDb);
}

void TxShowcaseUiTest::soloIsUnmistakable()
{
    Multiband m;
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    qint64 now = 1000;
    const auto talk = [&] {
        for (int i = 0; i < 8; ++i) {
            play(m.dsp, 0.3f, 33);
            m.view->frame(now += 33);
        }
    };
    const auto barColor = [&] {
        const QImage shot = m.view->grab().toImage();
        return shot.pixelColor((QPointF(6.0, StageView::kTopInset / 2.0)
                                * shot.devicePixelRatio()).toPoint());
    };
    const auto near = [](const QColor& a, const QColor& b) {
        return std::abs(a.red() - b.red()) + std::abs(a.green() - b.green())
            + std::abs(a.blue() - b.blue()) < 24;
    };
    const QColor accent = stagelight::paletteFor(m.view).accent;
    talk();
    QVERIFY(!near(barColor(), accent));
    QVERIFY(!m.view->spokenState().contains(QStringLiteral("Solo")));

    m.button(QStringLiteral("Low-mid solo"))->click();
    talk();
    QVERIFY(near(barColor(), accent));
    QVERIFY(m.view->isHeard(1));
    QVERIFY(!m.view->isHeard(0) && !m.view->isHeard(2) && !m.view->isHeard(3));
    QVERIFY(m.view->spokenState().startsWith(QStringLiteral("Solo: REC and PLAY give only Low-mid")));
    m.button(QStringLiteral("High solo"))->click();
    QVERIFY(m.view->isHeard(3));
    QVERIFY(m.view->spokenState().contains(QStringLiteral("only Low-mid + High.")));

    // Transmitting, every band goes out, and the picture says that instead.
    m.dsp.setOnAir(true);
    talk();
    for (int b = 0; b < MultibandView::kBands; ++b) {
        QVERIFY(m.view->isHeard(b));
    }
    QVERIFY(!near(barColor(), accent));
    QVERIFY(m.view->spokenState().contains(QStringLiteral("all four parts go out")));
    // When the voice stops, it no longer claims to be on the air.
    QTRY_VERIFY(!m.view->isHeard(0));
    m.dsp.setOnAir(false);
    talk();
    QVERIFY(!m.view->isHeard(0));

    m.dsp.setEnabled(false);
    QTRY_VERIFY(!m.view->isRunning());
    QVERIFY(m.view->isHeard(0));
    QVERIFY(m.view->spokenState().contains(QStringLiteral("Solo does nothing")));
    m.dsp.setEnabled(true);
    m.page.hide();
    QVERIFY(!m.dsp.solo(1));
    QVERIFY(m.view->isHeard(0));
}

void TxShowcaseUiTest::theMultibandRestsAndSleeps()
{
    Multiband m;
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    QTRY_VERIFY((play(m.dsp, 0.3f, 33), m.view->isAnimating()));
    QTRY_VERIFY(!m.view->isAnimating());
    QCOMPARE(m.view->spokenState(), QStringLiteral("No audio"));
    QCOMPARE(m.view->heldDb(1), 0.0f);
    m.dsp.setEnabled(false);
    QTRY_VERIFY(!m.view->isPolling());
    QCOMPARE(m.view->spokenState(), QStringLiteral("Multiband off"));
    m.dsp.setEnabled(true);
    QTRY_VERIFY(m.view->isPolling());
    m.page.hide();
    QVERIFY(!m.view->isPolling());
    for (const auto* timer : m.page.findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) {
        QVERIFY(!timer->isActive());
    }
}

// ── CFC ─────────────────────────────────────────────────────────────────

void TxShowcaseUiTest::theCfcShowsWhatComesOut()
{
    Cfc m;
    m.dsp.setBands({{200.0f, 10.0f, -4.0f}, {5000.0f, 10.0f, -4.0f}});
    m.page.syncControlsFromEngine();
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    qint64 now = 1000;
    // How far the stage moves a tone; the picture follows along.
    const auto moved = [&](float peak, int frames = 30) {
        for (int i = 0; i < frames; ++i) {
            play(m.dsp, peak, 33, 1000.0);
            m.view->frame(now += 33);
        }
        return static_cast<double>(m.dsp.outputPeakDb() - m.dsp.inputPeakDb());
    };
    const auto shown = [&] {
        return static_cast<double>(m.view->outputDb(1000.0) - m.view->voiceDb(1000.0));
    };
    const auto held = [&] { return m.view->heldDb(1000.0); };

    // Quiet: only lifted.
    QVERIFY(std::abs(moved(0.02f) - 10.0) < 0.5);
    QVERIFY(std::abs(shown() - 10.0) < 0.1);
    QVERIFY(held() < 0.05f);
    QCOMPARE(m.view->spokenState(), QStringLiteral("Quiet sound lifted by 10 dB. Nothing held back"));

    // A line brought down over a voice the stage has not held yet: no gold
    // before the stage reports some.
    m.dsp.setPrecompDb(20.0f);
    m.page.syncControlsFromEngine();
    m.view->frame(now += 33);
    QVERIFY(m.view->voiceDb(1000.0) < m.view->limitDb(1000.0));
    m.dsp.setBands({{200.0f, 20.0f, -4.0f}, {5000.0f, 20.0f, -4.0f}});
    m.page.syncControlsFromEngine();
    m.view->frame(now += 33);
    QVERIFY(m.view->voiceDb(1000.0) > m.view->limitDb(1000.0));
    QVERIFY(held() < 0.05f);
    m.dsp.setPrecompDb(0.0f);
    m.dsp.setBands({{200.0f, 10.0f, -4.0f}, {5000.0f, 10.0f, -4.0f}});
    m.page.syncControlsFromEngine();

    // Loud: what is over the line stays back.
    const double loud = moved(0.5f);
    QVERIFY(loud < 8.0);
    QVERIFY2(std::abs(shown() - loud) < 1.5, qPrintable(QStringLiteral("%1, not %2").arg(shown()).arg(loud)));
    QCOMPARE(m.view->limitDb(1000.0), -10.0);
    QVERIFY(std::abs(held() - (m.view->voiceDb(1000.0) + 10.0f)) < 0.05f);
    QVERIFY(m.view->heldDb(3000.0) < 0.05f);
    CfcLive live;
    QVERIFY(m.dsp.readLive(live));
    QVERIFY(std::abs(held() + *std::min_element(live.gainDb.begin(), live.gainDb.end())) < 0.5f);
    const QRegularExpression said(QStringLiteral("held back by up to ([0-9.]+) dB, at (1.0 kHz|980 Hz)$"));
    QVERIFY(std::abs(said.match(m.view->spokenState()).captured(1).toFloat() - held()) < 0.3f);

    // Pre-comp brings the line down and lifts as much more; Post-EQ and Post
    // turn what comes out.
    const float before = held();
    m.dsp.setPrecompDb(12.0f);
    m.dsp.setPostEqEnabled(true);
    m.dsp.setPostGainDb(-15.0f);
    m.page.syncControlsFromEngine();
    const double turned = moved(0.5f);
    QVERIFY(turned < -10.0);
    // Held this far, a pure tone comes out a little louder than its strongest
    // bin, whose neighbors are held less.
    QVERIFY2(std::abs(shown() - turned) < 2.5, qPrintable(QStringLiteral("%1, not %2").arg(shown()).arg(turned)));
    QCOMPARE(m.view->limitDb(1000.0), -22.0);
    QVERIFY(std::abs(held() - before - 12.0f) < 0.5f);

    // On the screen: gold from the line up to the voice, and none beside it.
    moved(0.3f);
    const QImage shot = m.view->grab().toImage();
    const auto gold = [&](double level) {
        // One tone is a spike, so within a pixel of it.
        const QPoint at = (QPointF(m.view->xFor(1000.0), m.view->yForVoice(level)) * shot.devicePixelRatio()).toPoint();
        for (const int beside : {-1, 0, 1}) {
            const QColor color = shot.pixelColor(at + QPoint(beside, 0));
            if (color.red() > color.blue() + 40) {
                return true;
            }
        }
        return false;
    };
    QVERIFY(m.view->yForVoice(-20.0) > m.view->yForVoice(-10.0) + 15.0);
    QVERIFY(gold(-15.0));  // clear of the mint line at -19
    QVERIFY(gold(static_cast<double>(m.view->voiceDb(1000.0)) - 2.0));
    QVERIFY(!gold(static_cast<double>(m.view->voiceDb(1000.0)) + 3.0));
    QVERIFY(!gold(-27.0));

    QVERIFY(std::abs(moved(0.005f, 40) - 3.0) < 0.5);
    QVERIFY(std::abs(shown() - 3.0) < 0.1);

    // Let go, the gold is gone at once, though the stage's figure falls for
    // seconds.
    moved(0.5f);
    moved(0.005f, 12);
    QVERIFY(m.dsp.readLive(live));
    QVERIFY(*std::min_element(live.gainDb.begin(), live.gainDb.end()) < -1.0f);
    QVERIFY(held() < 0.05f);

    // Post counts without Post-EQ, too.
    m.dsp.setPrecompDb(0.0f);
    m.dsp.setPostEqEnabled(false);
    m.dsp.setPostGainDb(-20.0f);
    m.page.syncControlsFromEngine();
    QVERIFY(std::abs(moved(0.02f) + 10.0) < 0.5);
    QVERIFY(m.view->spokenState().startsWith(QStringLiteral("Quiet sound lowered by 10 dB.")));

    // A range of pitches, to half a dB; with a sign only where it goes both ways.
    m.dsp.setBands({{200.0f, 10.0f, 0.0f}, {300.0f, 10.0f, 0.0f}, {3000.0f, 12.5f, 0.0f}, {5000.0f, 12.5f, 0.0f}});
    const std::pair<float, QString> readings[]{
        {0.0f, QStringLiteral("Quiet sound lifted by 10 to 12.5 dB.")},
        {-11.0f, QStringLiteral("Quiet sound moved by \u22121 to +1.5 dB.")},
        {-20.0f, QStringLiteral("Quiet sound lowered by 7.5 to 10 dB.")}};
    for (const auto& [post, words] : readings) {
        m.dsp.setPostGainDb(post);
        m.page.syncControlsFromEngine();
        moved(0.02f, 2);
        QVERIFY2(m.view->spokenState().startsWith(words), qPrintable(m.view->spokenState()));
    }
}

void TxShowcaseUiTest::theVoiceShowsFromEndToEnd()
{
    // A tone near each end of what is heard shows where it is, on both pages
    // that draw the voice pitch by pitch.
    Cfc m;
    m.dsp.setBands({{200.0f, 6.0f, 0.0f}, {5000.0f, 6.0f, 0.0f}});
    m.page.syncControlsFromEngine();
    m.page.show();
    Exciter e;
    e.page.show();
    Multiband b;
    b.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page) && QTest::qWaitForWindowExposed(&e.page));
    QVERIFY(m.view->xFor(20.0) < m.view->xFor(25.0) && m.view->xFor(15000.0) < m.view->xFor(20000.0));
    qint64 now = 1000;
    for (const double hz : {25.0, 15000.0}) {
        double phase = 0.0;
        for (int i = 0; i < 40; ++i) {
            std::vector<float> block(1584 * 2);
            for (std::size_t f = 0; f < 1584; ++f) {
                block[f * 2] = block[f * 2 + 1] = static_cast<float>(0.05 * std::sin(phase));
                phase += 2.0 * std::numbers::pi * hz / kRate;
            }
            std::vector<float> same = block;
            std::vector<float> bands = block;
            m.dsp.process(block.data(), 1584, 2);
            e.dsp.process(same.data(), 1584, 2);
            m.view->frame(now += 33);
            e.view->frame(now);
            b.dsp.process(bands.data(), 1584, 2);
            b.view->frame(now);
        }
        // As loud as it is, there and nowhere else, and moved as far as shown.
        const float level = m.view->voiceDb(hz);
        QVERIFY2(level > -32.0f && level < -24.0f, qPrintable(QStringLiteral("%1 Hz: %2").arg(hz).arg(level)));
        QVERIFY(m.view->voiceDb(hz < 100.0 ? 100.0 : 10000.0) < level - 25.0f);
        QVERIFY(m.view->voiceDb(hz < 100.0 ? 50.0 : 14000.0) < level - 3.0f);  // one bin on
        QVERIFY(m.view->voiceDb(1000.0) < level - 25.0f);
        const float gain = m.dsp.outputPeakDb() - m.dsp.inputPeakDb();
        QVERIFY2(std::abs(m.view->outputDb(hz) - level - gain) < 0.3f, qPrintable(QString::number(gain)));
        QVERIFY(e.view->voiceDb(hz) > -40.0f);
        QVERIFY(e.view->voiceDb(1000.0) < e.view->voiceDb(hz) - 25.0f);
        // The outer bands have no outer edge.
        const int band = hz < 100.0 ? 0 : 3;
        QVERIFY2(b.view->voiceDb(band) > -32.0f && b.view->voiceDb(3 - band) < b.view->voiceDb(band) - 20.0f,
                 qPrintable(QStringLiteral("%1 %2").arg(b.view->voiceDb(band)).arg(b.view->voiceDb(3 - band))));

        // On the screen: lit at the tone, dark beside it.
        const QImage shot = m.view->grab().toImage();
        const auto light = [&](double at) {
            return shot.pixelColor((QPointF(m.view->xFor(at), m.view->yForVoice(static_cast<double>(level) - 8.0))
                                    * shot.devicePixelRatio()).toPoint()).lightnessF();
        };
        QVERIFY(light(hz) > light(700.0) + 0.05f);
    }

    // The axis goes on past the highest band there can be.
    QVERIFY(m.view->curve()->addBand(15000.0));
    QCOMPARE(m.view->curve()->bands().back().hz, ClientCfc::kMaxHz);
    QCOMPARE(m.dsp.bands().back().hz, ClientCfc::kMaxHz);
    QVERIFY(!m.view->curve()->addBand(12000.0));
}

void TxShowcaseUiTest::theCfcsControlsAreTheSame()
{
    Cfc m;
    QSignalSpy saved(&m.audio, &AudioEngine::clientCfcStateChanged);
    const auto band = [&](std::size_t i) { return m.dsp.bands()[i]; };
    auto* choice = m.page.findChild<QSpinBox*>();
    QVERIFY(choice);
    QCOMPARE(choice->accessibleName(), QStringLiteral("Band"));
    QCOMPARE(choice->text(), QStringLiteral("Band 1 of 5"));
    QTest::keyClick(choice, Qt::Key_Up);
    QCOMPARE(m.view->curve()->selectedBand(), 1);

    // The arrows go round both ways, and stand between - and +.
    auto* previous = m.button(QStringLiteral("Previous band"));
    auto* next = m.button(QStringLiteral("Next band"));
    auto* add = m.button(QStringLiteral("Add band"));
    auto* remove = m.button(QStringLiteral("Remove band"));
    QVERIFY(previous && next && add && remove);
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    const std::vector<QWidget*> order{remove, previous, choice, next, add};
    for (std::size_t i = 1; i < order.size(); ++i) {
        QVERIFY(order[i - 1]->geometry().right() < order[i]->x());
        QCOMPARE(order[i]->y(), order[0]->y());
    }
    previous->click();
    previous->click();
    QCOMPARE(m.view->curve()->selectedBand(), 4);
    next->click();
    QCOMPARE(m.view->curve()->selectedBand(), 0);
    next->click();
    next->click();
    QCOMPARE(m.view->curve()->selectedBand(), 2);

    // Six knobs in one row: the band's three under the selector, the rest right.
    const std::vector<const char*> row{"Band frequency", "Band compression", "Band post-EQ",
                                       "Pre-comp", "Post", "CFC FFT size"};
    for (const QSize size : {QSize(376, 330), QSize(500, 420), QSize(900, 640)}) {
        m.page.resize(size);
        QCoreApplication::processEvents();
        for (std::size_t i = 0; i < row.size(); ++i) {
            const auto* knob = knobNamed(m.page, QLatin1String(row[i]));
            QVERIFY2(knob, row[i]);
            QVERIFY(m.page.rect().contains(knob->geometry()));
            if (i > 0) {
                const auto* before = knobNamed(m.page, QLatin1String(row[i - 1]));
                QCOMPARE(knob->y(), before->y());
                QVERIFY2(before->geometry().right() < knob->x(), row[i]);
            }
        }
        const QRect pre = knobNamed(m.page, QStringLiteral("Pre-comp"))->geometry();
        const QRect post = knobNamed(m.page, QStringLiteral("Post"))->geometry();
        QVERIFY(std::abs(m.button(QStringLiteral("Post-EQ"))->geometry().center().x()
                         - pre.united(post).center().x()) <= 1);
        QCOMPARE(m.button(QStringLiteral("Post-EQ"))->y(), choice->y());
        QVERIFY(add->geometry().right() <= knobNamed(m.page, QStringLiteral("Band post-EQ"))->geometry().right() + 1);
    }

    // The band's knobs set the chosen band and no other.
    const std::vector<ClientCfc::Band> was = m.dsp.bands();
    const auto ends = [&](const QString& name, float low, float high, const std::function<float()>& now) {
        auto* knob = knobNamed(m.page, name);
        for (const auto& [key, value] : {std::pair{Qt::Key_End, high}, {Qt::Key_Home, low}}) {
            const qsizetype saves = saved.size();
            QTest::keyClick(knob, key);
            QCOMPARE(now(), value);
            QCOMPARE(knob->value(), value);
            QVERIFY(saved.size() > saves);
        }
    };
    ends(QStringLiteral("Band compression"), 0.0f, ClientCfc::kMaxCompDb, [&] { return band(2).compDb; });
    ends(QStringLiteral("Band post-EQ"), -ClientCfc::kMaxEqDb, ClientCfc::kMaxEqDb, [&] { return band(2).eqDb; });
    // A band stops at its neighbors, and the knob shows it there.
    ends(QStringLiteral("Band frequency"), was[1].hz + 1.0f, was[3].hz - 1.0f, [&] { return band(2).hz; });
    QCOMPARE(m.view->curve()->selectedBand(), 2);
    for (const std::size_t other : {0U, 1U, 3U, 4U}) {
        QVERIFY(m.dsp.bands()[other] == was[other]);
    }
    // Every step moves it, the fine ones at the low end too.
    auto* hz = knobNamed(m.page, QStringLiteral("Band frequency"));
    choice->setValue(1);
    QTest::keyClick(hz, Qt::Key_Home);
    QCOMPARE(band(0).hz, ClientCfc::kMinHz);
    for (int i = 0; i < 5; ++i) {
        const float before = band(0).hz;
        QTest::keyClick(hz, Qt::Key_Up, Qt::ShiftModifier);
        QVERIFY(band(0).hz > before);
    }
    // Typed, as in every knob.
    auto* typed = hz->findChild<QLineEdit*>();
    typed->setText(QStringLiteral("640"));
    QTest::keyClick(typed, Qt::Key_Return);
    QCOMPARE(band(0).hz, 640.0f);
    choice->setValue(3);

    // Bands without the mouse, from the fewest to the most.
    remove->click();
    QCOMPARE(m.dsp.bands().size(), std::size_t{4});
    QCOMPARE(choice->text(), QStringLiteral("Band 3 of 4"));
    while (remove->isEnabled()) {
        remove->click();
    }
    QCOMPARE(static_cast<int>(m.dsp.bands().size()), ClientCfc::kMinBands);
    add->click();
    QCOMPARE(m.dsp.bands().size(), std::size_t{3});
    QCOMPARE(choice->value(), 2);
    QVERIFY(std::abs(band(1).hz - std::sqrt(band(0).hz * band(2).hz)) < 1.0f);
    choice->setValue(3);  // the last one, which has no next
    const float last = band(2).hz;
    add->click();
    QCOMPARE(choice->value(), 3);
    QCOMPARE(band(3).hz, last);
    m.page.activateWindow();
    add->setFocus();
    const bool focused = add->hasFocus();
    while (add->isEnabled()) {
        add->click();
    }
    // The longest name fits the smallest page.
    m.page.resize(376, 330);
    QCoreApplication::processEvents();
    choice->setValue(ClientCfc::kMaxBands);
    QCOMPARE(choice->text(), QStringLiteral("Band 10 of 10"));
    const auto* figure = choice->findChild<QLineEdit*>();
    QVERIFY(QFontMetrics(figure->font()).horizontalAdvance(choice->text()) + 4 <= figure->width());
    // Space must not go on to the next button.
    QVERIFY(!focused || choice->hasFocus());
    QCOMPARE(static_cast<int>(m.dsp.bands().size()), ClientCfc::kMaxBands);

    const auto turn = [&](const QString& name, float low, float high, float start,
                          const std::function<float()>& now) {
        auto* knob = knobNamed(m.page, name);
        QVERIFY(knob);
        QTest::keyClick(knob, Qt::Key_End);
        QCOMPARE(now(), high);
        QTest::keyClick(knob, Qt::Key_Home);
        QCOMPARE(now(), low);
        QTest::mouseDClick(knob, Qt::LeftButton);
        QCOMPARE(now(), start);
    };
    turn(QStringLiteral("Pre-comp"), 0.0f, ClientCfc::kMaxPrecompDb, ClientCfc::kDefaultPrecompDb,
         [&] { return m.dsp.precompDb(); });
    turn(QStringLiteral("Post"), ClientCfc::kMinPostGainDb, ClientCfc::kMaxPostGainDb, ClientCfc::kDefaultPostGainDb,
         [&] { return m.dsp.postGainDb(); });
    auto* postEq = m.button(QStringLiteral("Post-EQ"));
    QVERIFY(!m.dsp.postEqEnabled());
    postEq->click();
    QVERIFY(m.dsp.postEqEnabled());

    // The size, the delay it adds and how much longer PTT is held for it.
    m.page.resize(500, 420);
    auto* fft = knobNamed(m.page, QStringLiteral("CFC FFT size"));
    const auto says = [&](const QString& text) {
        const auto labels = m.page.findChildren<QLabel*>();
        return std::any_of(labels.begin(), labels.end(),
                           [&](const QLabel* label) { return label->text() == text; });
    };
    for (const auto& [size, delay, hold] : {std::tuple{2048, 43, 50}, {4096, 85, 90},
                                            {8192, 171, 180}, {16384, 341, 350}}) {
        QCOMPARE(m.dsp.fftSize(), size);
        QVERIFY(says(QStringLiteral("Delay %1 ms").arg(delay)));
        QVERIFY(fft->toolTip().contains(QStringLiteral("%1 ms longer").arg(hold)));
        QCOMPARE(fft->accessibleDescription(), fft->toolTip());
        for (const int wide : {376, 449, 450, 500}) {
            m.page.resize(wide, 420);
            QCoreApplication::processEvents();
            const auto labels = m.page.findChildren<QLabel*>();
            const auto shown = std::find_if(labels.begin(), labels.end(), [&](const QLabel* label) {
                return label->text().endsWith(QStringLiteral("%1 ms").arg(delay));
            });
            QVERIFY(shown != labels.end());
            QVERIFY2((*shown)->sizeHint().width() <= (*shown)->width(), qPrintable((*shown)->text()));
        }
        QTest::keyClick(fft, Qt::Key_Right);
    }
    // A drag rests on a size, never between two, and saves once for each.
    QTest::keyClick(fft, Qt::Key_Home);
    const qsizetype saves = saved.size();
    const QPoint grip = fft->rect().center();
    QTest::mousePress(fft, Qt::LeftButton, {}, grip);
    for (int up = 1; up <= 60; ++up) {
        QTest::mouseMove(fft, grip - QPoint(0, up));
        QCOMPARE(fft->value(), std::round(fft->value()));
    }
    QTest::mouseRelease(fft, Qt::LeftButton, {}, grip - QPoint(0, 60));
    QCOMPARE(m.dsp.fftSize(), 4096);
    QCOMPARE(saved.size(), saves + 1);
}

void TxShowcaseUiTest::bothCfcCurvesCanBeDragged()
{
    Cfc m;
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    auto* hands = m.view->curve();
    const auto drag = [&](double hz, double db, double toHz, double toDb) {
        const auto at = [&](double h, double d) {
            return hands->mapFrom(m.view, QPointF(m.view->xFor(h), m.view->yForGain(d))).toPoint();
        };
        QTest::mousePress(hands, Qt::LeftButton, {}, at(hz, db));
        QTest::mouseMove(hands, at(toHz, toDb));
        QTest::mouseRelease(hands, Qt::LeftButton, {}, at(toHz, toDb));
    };
    m.dsp.setPostEqEnabled(true);
    m.page.syncControlsFromEngine();
    const QImage was = m.view->grab().toImage();
    drag(1000.0, 5.0, 700.0, 15.0);
    QCOMPARE(m.view->curve()->selectedBand(), 1);
    QVERIFY(std::abs(m.dsp.bands()[1].hz - 700.0f) < 20.0f);
    QVERIFY(std::abs(m.dsp.bands()[1].compDb - 15.0f) <= 0.5f);
    QCOMPARE(m.dsp.bands()[1].eqDb, 7.0f);
    QCOMPARE(knobNamed(m.page, QStringLiteral("Band compression"))->value(), m.dsp.bands()[1].compDb);
    drag(200.0, 7.0, 200.0, -10.0);
    QVERIFY(std::abs(m.dsp.bands()[0].eqDb + 10.0f) <= 0.5f);
    QCOMPARE(m.dsp.bands()[0].compDb, 0.0f);
    // And the picture draws them there.
    QVERIFY(m.view->grab().toImage() != was);
}

void TxShowcaseUiTest::aetherVoiceIsInTheChain()
{
    AudioEngine audio;
    ClientChainWidget chain;
    chain.resize(260, 100);
    chain.setAudioEngine(&audio);
    chain.show();
    QVERIFY(QTest::qWaitForWindowExposed(&chain));
    (void)chain.grab();
    const QPoint at = chain.voiceBoxRect().center().toPoint();
    QVERIFY(chain.rect().contains(at));
    const bool was = audio.clientClarityTxEnabled();
    const auto putBack = qScopeGuard([&] { audio.setClientClarityTxEnabled(was); });
    const auto order = audio.txChainStages();
    QTest::mouseClick(&chain, Qt::LeftButton, {}, at);
    QTRY_COMPARE(audio.clientClarityTxEnabled(), !was);
    // Its place is fixed: pulling at it moves nothing.
    QTest::mousePress(&chain, Qt::LeftButton, {}, at);
    QTest::mouseMove(&chain, at - QPoint(60, 0));
    QTest::mouseRelease(&chain, Qt::LeftButton, {}, at - QPoint(60, 0));
    QCOMPARE(audio.txChainStages(), order);
    QTest::qWait(QApplication::doubleClickInterval() + 200);
    QCOMPARE(audio.clientClarityTxEnabled(), !was);
    QSignalSpy opened(&chain, &ClientChainWidget::editRequested);
    QTest::mouseDClick(&chain, Qt::LeftButton, {}, at);
    QCOMPARE(opened.count(), 1);
}

void TxShowcaseUiTest::theCfcRestsAndSleeps()
{
    Cfc m;
    m.page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&m.page));
    QTRY_VERIFY((play(m.dsp, 0.3f, 33), m.view->isAnimating()));
    QTRY_VERIFY(!m.view->isAnimating());
    QCOMPARE(m.view->spokenState(), QStringLiteral("No audio"));
    m.dsp.setEnabled(false);
    QTRY_VERIFY(!m.view->isPolling());
    QCOMPARE(m.view->spokenState(), QStringLiteral("CFC off"));
    m.dsp.setEnabled(true);
    QTRY_VERIFY(m.view->isPolling());
    m.page.hide();
    QVERIFY(!m.view->isPolling());
    for (const auto* timer : m.page.findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) {
        QVERIFY(!timer->isActive());
    }
    // Nobody looks, so the stage stops measuring.
    CfcLive live;
    QVERIFY(m.dsp.readLive(live));
    const auto frames = live.frames;
    play(m.dsp, 0.3f, 200);
    QVERIFY(m.dsp.readLive(live));
    QCOMPARE(live.frames, frames);
}

// Both pages open and reading, against the same stages with nobody looking.
void TxShowcaseUiTest::watchingChangesNoSample()
{
    const auto heard = [](auto& stage, const std::function<void()>& look) {
        std::vector<float> all;
        for (int block = 0; block < 60; ++block) {
            std::vector<float> audio(2 * 512);
            for (int i = 0; i < 512; ++i) {
                const double t = 2.0 * std::numbers::pi * (block * 512 + i) / kRate;
                audio[static_cast<std::size_t>(2 * i)] = audio[static_cast<std::size_t>(2 * i + 1)] =
                    static_cast<float>(0.4 * std::sin(310.0 * t) + 0.3 * std::sin(1730.0 * t));
            }
            stage.process(audio.data(), 512, 2);
            look();
            all.insert(all.end(), audio.begin(), audio.end());
        }
        return all;
    };
    const auto none = [] {};
    Cfc bareCfc;
    const std::vector<float> cfcAlone = heard(bareCfc.dsp, none);
    Cfc cfc;
    cfc.page.show();
    qint64 now = 1000;
    QVERIFY(heard(cfc.dsp, [&] { cfc.view->frame(now += 33); }) == cfcAlone);
    CfcLive live;
    QVERIFY(cfc.dsp.readLive(live) && !bareCfc.dsp.readLive(live));
    QVERIFY(*std::max_element(cfcAlone.begin(), cfcAlone.end()) > 0.1f);

    Multiband bareBands;
    const std::vector<float> bandsAlone = heard(bareBands.dsp, none);
    Multiband bands;
    bands.page.show();
    QVERIFY(heard(bands.dsp, [&] { bands.view->frame(now += 33); }) == bandsAlone);
}

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("tx-showcase-ui"));
    if (!settings.isValid()) { return 1; }
    QApplication app(argc, argv);
    // Standalone widget tests bypass main.cpp's bundled-font registration, and
    // widths depend on the font: without Inter they are another font's.
    for (const char* font : {":/fonts/Inter-Regular.ttf", ":/fonts/Inter-Bold.ttf"}) {
        if (QFontDatabase::addApplicationFont(QString::fromLatin1(font)) < 0) {
            std::fprintf(stderr, "Could not load bundled test font: %s\n", font);
            return 1;
        }
    }
    AppSettings::instance().load();
    TxShowcaseUiTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tx_showcase_ui_test.moc"
