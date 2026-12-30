// AetherTX's AetherVoice control, through the real window: the shipped data
// file loads, the tab checkbox and the slider change the stage by mouse,
// keyboard and accessibility, the row is fixed ahead of Final Output, and
// everything that keeps the stage from working as intended is said in words.
// No radio, no audio device, isolated settings.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientComp.h"
#include "gui/AetherialAudioStrip.h"
#include "gui/AetherVoiceDial.h"
#include "gui/PooDooLogo.h"
#include "gui/StageTabBar.h"
#include "gui/StripAetherVoicePanel.h"
#include "models/TransmitModel.h"

#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QtTest>
#include <QWheelEvent>

#include <cmath>

using namespace AetherSDR;

namespace {

struct Window {
    AudioEngine audio;
    AetherialAudioStrip strip{&audio};
    QCheckBox* box{strip.findChild<QCheckBox*>(QStringLiteral("aetherTxEnableAetherVoice"))};
    QPushButton* tab{strip.findChild<QPushButton*>(QStringLiteral("aetherTxTabAetherVoice"))};
    QSlider* amount{strip.findChild<QSlider*>(QStringLiteral("aetherVoiceAmountSlider"))};
    QLabel* status{strip.findChild<QLabel*>(QStringLiteral("aetherVoiceStatus"))};
    QLabel* warning{strip.findChild<QLabel*>(QStringLiteral("aetherVoiceWarning"))};
    QLabel* guidance{strip.findChild<QLabel*>(QStringLiteral("aetherVoiceGuidance"))};
    bool complete() const { return box && tab && amount && status && warning && guidance; }
    ~Window() { AppSettings::instance().remove(QStringLiteral("ClientClarityTx")); }
};

// The dial on its own with readings the test sets, over a made-up band.
struct Dial {
    static constexpr int kLowHz = 180;
    AetherVoiceDial dial;
    ClarityLive live;
    qint64 now{1000};

    explicit Dial(int bands = 24, int highHz = 2700)
    {
        live.bands = bands;
        live.lowHz = kLowHz;
        live.highHz = highHz;
        for (int b = 0; b < bands; ++b) {
            const auto i = static_cast<std::size_t>(b);
            live.hz[i] = 220.0f + static_cast<float>((highHz - 260) * b) / static_cast<float>(bands - 1);
            live.gainDb[i] = 20.0f * std::sin(static_cast<float>(b));
            live.levelDb[i] = 0.0f;
        }
        dial.setMotionPreference(Qt::MotionPreference::NoPreference);
        dial.setSource({[this](ClarityLive& out) { out = live; return true; },
                        []() { return -6.0f; }});
        dial.resize(480, 300);
        dial.setBand(kLowHz, highHz);
        dial.setValue(75);
    }
    void frames(int count, bool speech)
    {
        for (int i = 0; i < count; ++i) {
            live.hops += 4;
            live.speech = speech;
            now += AetherVoiceDial::kFrameMs;
            dial.frame(now);
        }
    }
    QImage picture() { return dial.grab().toImage(); }
};

}  // namespace

class TxAetherVoiceUiTest : public QObject {
    Q_OBJECT

private slots:
    void theShippedDataFileRuns();
    void theCheckboxSwitchesTheStage();
    void theSliderSetsTheAmount();
    void theRowIsNotPartOfTheChainOrder();
    void warnsAboutWhatTheRadioDoesAfterIt();
    void turnsTheRadiosProcessorOffOnlyWhenAsked();
    void saysWhenTheModeKeepsItOut();
    void missingDataLocksTheControlAndSaysWhy();
    void theCompressorSaysItsPhaseStandsBy();
    void saysWhenTheRadioCompresses();
    void aWideFilterKeepsItOutAndSaysSo();
    void wideWeightsFollowTheFilter();
    void theRowShowsStateAndAmount();
    void theRowAndThePageSayWhatItDoes();
    void theDialIsAMouseAndWheelSlider();
    void theDialSpeaksItsValue();
    void theDialHasATimerOnlyWhileVisibleAndRunning();
    void theDialMovesOnlyWithSpeech();
    void reducedMotionShowsReadingsWithoutTrails();
    void theDialTakesAnyBandLayout_data();
    void theDialTakesAnyBandLayout();
    void theDialFollowsABandChange();
    void mainWindowFeedsIt();
};

void TxAetherVoiceUiTest::theShippedDataFileRuns()
{
    AudioEngine audio;
    QCOMPARE(audio.clientClarityTxData(), AudioEngine::ClarityData::Ready);
    QVERIFY(audio.clientClarityTxDelayMs() > 0.0);
    QVERIFY(audio.clientClarityTxDelayMs() < 100.0);
}

void TxAetherVoiceUiTest::theCheckboxSwitchesTheStage()
{
    Window w;
    QVERIFY(w.complete());
    QVERIFY(!w.box->isChecked());
    QVERIFY(w.status->text().startsWith(QStringLiteral("Off.")));
    w.box->click();
    QVERIFY(w.audio.clientClarityTxRuns());
    const AudioEngine::AudioBand sent = w.audio.clientClarityTxBand();
    QVERIFY(w.status->text().startsWith(QStringLiteral("Limits transmit audio to %1–%2 Hz")
                                            .arg(sent.lowHz).arg(sent.highHz)));
    QVERIFY(w.warning->isHidden());
    w.box->click();
    QVERIFY(!w.audio.clientClarityTxEnabled());
}

void TxAetherVoiceUiTest::theSliderSetsTheAmount()
{
    Window w;
    QVERIFY(w.complete());
    QCOMPARE(w.amount->value(), 75);
    w.tab->click();
    w.strip.show();
    w.amount->setFocus();
    QTest::keyClick(w.amount, Qt::Key_Right);
    QCOMPARE(w.audio.clientClarityTxPercent(), 76);
    QTest::keyClick(w.amount, Qt::Key_PageDown);
    QCOMPARE(w.audio.clientClarityTxPercent(), 66);
    QTest::keyClick(w.amount, Qt::Key_Home);
    QCOMPARE(w.audio.clientClarityTxPercent(), 0);
    const QString natural = w.guidance->text();
    QTest::keyClick(w.amount, Qt::Key_End);
    QCOMPARE(w.audio.clientClarityTxPercent(), 100);
    QVERIFY(w.guidance->text() != natural);

    auto* accessible = QAccessible::queryAccessibleInterface(w.amount);
    QVERIFY(accessible && accessible->valueInterface());
    QCOMPARE(accessible->role(), QAccessible::Slider);
    QVERIFY(accessible->text(QAccessible::Name).contains(QStringLiteral("AetherVoice")));
    QCOMPARE(accessible->text(QAccessible::Value), QStringLiteral("100 percent, Pile-up"));
    accessible->valueInterface()->setCurrentValue(50);
    QCOMPARE(w.audio.clientClarityTxPercent(), 50);

    // A profile load or BYPASS moves the control, not the other way round.
    w.audio.setClientClarityTxPercent(20);
    QCOMPARE(w.amount->value(), 20);
}

void TxAetherVoiceUiTest::theRowIsNotPartOfTheChainOrder()
{
    Window w;
    QVERIFY(w.complete());
    QVERIFY(w.strip.findChild<QWidget*>(QStringLiteral("aetherTxGripReverb")));
    QVERIFY(!w.strip.findChild<QWidget*>(QStringLiteral("aetherTxGripAetherVoice")));
    const auto before = w.audio.txChainStages();
    w.box->click();
    QCOMPARE(w.audio.txChainStages(), before);
    QCOMPARE(static_cast<int>(AetherialAudioStrip::AetherVoice) + 1,
             static_cast<int>(AetherialAudioStrip::Output));
}

void TxAetherVoiceUiTest::warnsAboutWhatTheRadioDoesAfterIt()
{
    Window w;
    QVERIFY(w.complete());
    w.audio.setTxAudioPassband(300, 2700);
    w.strip.setRadioVoiceStages(QStringLiteral("PROC"), QStringLiteral("Phone/CW"));
    QVERIFY(w.warning->isHidden());  // switched off, nothing to warn about
    w.box->click();
    QVERIFY(!w.warning->isHidden());
    QVERIFY(w.warning->text().contains(QStringLiteral("PROC")));
    QVERIFY(w.warning->text().contains(QStringLiteral("300")));
    QCOMPARE(w.warning->accessibleDescription(), w.warning->text());

    w.strip.setRadioVoiceStages(QString(), QString());
    QVERIFY(!w.warning->text().contains(QStringLiteral("PROC")));
    const AudioEngine::AudioBand sent = w.audio.clientClarityTxBand();
    w.audio.setTxAudioPassband(sent.lowHz, sent.highHz);
    QVERIFY(w.warning->isHidden());
    w.audio.setTxAudioPassband(sent.lowHz, sent.highHz - 50);
    QVERIFY(!w.warning->isHidden());
    w.audio.setTxAudioPassband(0, 0);  // unknown
    QVERIFY(w.warning->isHidden());
}

void TxAetherVoiceUiTest::turnsTheRadiosProcessorOffOnlyWhenAsked()
{
    Window w;
    QVERIFY(w.complete());
    auto* off = w.strip.findChild<QPushButton*>(QStringLiteral("aetherVoiceProcessorOff"));
    QVERIFY(off);
    // What MainWindow does with the request, on a model of its own.
    TransmitModel tx;
    tx.setSpeechProcessorEnable(true);
    const auto sync = [&w, &tx] {
        const QString on = tx.speechProcessorEnable() ? QStringLiteral("PROC") : QString();
        w.strip.setRadioVoiceStages(on, QStringLiteral("Phone/CW"), on);
    };
    connect(&tx, &TransmitModel::micStateChanged, &w.strip, sync);
    connect(&w.strip, &AetherialAudioStrip::radioProcessorOffRequested, &w.strip,
            [&tx] { tx.setSpeechProcessorEnable(false); });
    QSignalSpy asked(&w.strip, &AetherialAudioStrip::radioProcessorOffRequested);
    QSignalSpy commands(&tx, &TransmitModel::speechProcessorCommandIssued);
    w.tab->click();
    w.strip.show();
    sync();
    QVERIFY(off->isHidden());  // the stage is off: nothing is processed twice
    w.box->click();
    QVERIFY(!off->isHidden());
    QCOMPARE(off->text(), QStringLiteral("Turn PROC off"));
    QVERIFY(w.warning->text().contains(QStringLiteral("PROC is on")));
    // Switching the stage, its amount, the filter: none of it asks.
    w.box->click();
    w.box->click();
    w.amount->setValue(30);
    w.audio.setTxAudioPassband(100, 3000);
    QCOMPARE(asked.count(), 0);
    QCOMPARE(commands.count(), 0);
    QVERIFY(tx.speechProcessorEnable());

    // By keyboard, and with something to say to a screen reader.
    QVERIFY(off->focusPolicy() & Qt::TabFocus);
    QAccessibleInterface* a11y = QAccessible::queryAccessibleInterface(off);
    QVERIFY(a11y && a11y->role() == QAccessible::Button);
    QCOMPARE(a11y->text(QAccessible::Name), off->text());
    QVERIFY(a11y->text(QAccessible::Description).contains(QStringLiteral("Phone/CW")));
    w.strip.activateWindow();
    off->setFocus();
    QCOMPARE(w.strip.focusWidget(), off);
    QTest::keyClick(off, Qt::Key_Space);
    QCOMPARE(w.strip.focusWidget(), w.amount);  // it went, the keyboard stays here
    QCOMPARE(asked.count(), 1);
    QCOMPARE(commands.count(), 1);
    QCOMPARE(commands.first().at(0).toBool(), false);
    QVERIFY(off->isHidden());
    QVERIFY(w.warning->isHidden());
    // Off again: PROC stays as the operator left it.
    w.box->click();
    QCOMPARE(commands.count(), 1);

    // The HL2's stages have no such command; the page names the applet.
    w.box->click();
    w.strip.setRadioVoiceStages(QStringLiteral("LVLR"), QStringLiteral("TX proc"));
    QVERIFY(off->isHidden());
    QVERIFY(w.warning->text().contains(QStringLiteral("TX proc applet")));
}

void TxAetherVoiceUiTest::saysWhenTheModeKeepsItOut()
{
    Window w;
    QVERIFY(w.complete());
    w.box->click();
    w.audio.setTxVoiceMode(false);
    QVERIFY(w.status->text().startsWith(QStringLiteral("Standing by")));
    QVERIFY(w.box->isChecked());
    w.audio.setTxVoiceMode(true);
    QVERIFY(w.status->text().startsWith(QStringLiteral("Limits")));
}

void TxAetherVoiceUiTest::missingDataLocksTheControlAndSaysWhy()
{
    Window w;
    QVERIFY(w.complete());
    // A second engine whose data never loaded, as a broken package leaves it.
    AudioEngine audio;
    audio.setClientClarityTxEnabled(true);
    QCOMPARE(audio.loadClientClarityData(QStringLiteral(":/clarity/none.bin")),
             AudioEngine::ClarityData::Missing);
    AetherialAudioStrip strip(&audio);
    auto* box = strip.findChild<QCheckBox*>(QStringLiteral("aetherTxEnableAetherVoice"));
    auto* tab = strip.findChild<QPushButton*>(QStringLiteral("aetherTxTabAetherVoice"));
    auto* amount = strip.findChild<QSlider*>(QStringLiteral("aetherVoiceAmountSlider"));
    auto* warning = strip.findChild<QLabel*>(QStringLiteral("aetherVoiceWarning"));
    QVERIFY(box && tab && amount && warning);
    QVERIFY(!box->isEnabled());
    QVERIFY(!box->isChecked());
    QVERIFY(!amount->isEnabled());
    QVERIFY(tab->text().contains(QStringLiteral("Not available")));
    QVERIFY(!warning->isHidden());
    QVERIFY(warning->text().contains(QStringLiteral("missing")));
    QCOMPARE(amount->accessibleDescription(), warning->text());
}

void TxAetherVoiceUiTest::theCompressorSaysItsPhaseStandsBy()
{
    Window w;
    QVERIFY(w.complete());
    w.audio.clientCompTx()->setPhaseRotatorStages(4);
    auto* comp = w.strip.findChild<QPushButton*>(QStringLiteral("aetherTxTabCompressor"));
    auto* notice = w.strip.findChild<QLabel*>(QStringLiteral("aetherTxStageOwnerNotice"));
    QVERIFY(comp && notice);
    comp->click();
    QVERIFY(notice->isHidden());
    w.box->click();
    QVERIFY(!notice->isHidden());
    QVERIFY(notice->text().contains(QStringLiteral("Phase")));
    w.box->click();
    QVERIFY(notice->isHidden());
}

void TxAetherVoiceUiTest::saysWhenTheRadioCompresses()
{
    Window w;
    QVERIFY(w.complete());
    w.strip.setStageInUseByRadio(AetherialAudioStrip::AetherVoice, QStringLiteral("COMP is on."));
    QVERIFY(w.tab->text().contains(QStringLiteral("In use by the radio")));
    QVERIFY(w.box->isEnabled());
    w.tab->click();
    QCOMPARE(w.strip.stageOwnerNotice(), QStringLiteral("COMP is on."));
}

void TxAetherVoiceUiTest::aWideFilterKeepsItOutAndSaysSo()
{
    Window w;
    QVERIFY(w.complete());
    QCOMPARE(w.audio.loadClientClarityData(
                 QStringLiteral(AETHER_SOURCE_DIR "/tests/fixtures/clarity/small.bin")),
             AudioEngine::ClarityData::Ready);  // one band, whatever ships
    const AudioEngine::AudioBand sent = w.audio.clientClarityTxBand();
    QVERIFY(sent.highHz > sent.lowHz);
    w.audio.setTxAudioPassband(50, 4000);
    // Before it is switched on, the page already names the limit.
    QVERIFY(w.status->text().contains(QStringLiteral("limits transmit audio to %1 kHz")
                                          .arg(sent.highHz / 1000.0)));
    w.box->click();
    QVERIFY(!w.audio.clientClarityTxRuns());
    QVERIFY(w.audio.clientClarityTxEnabled());
    QVERIFY(!w.warning->isHidden());
    QVERIFY(w.warning->text().contains(QStringLiteral("4 kHz")));
    QVERIFY(w.warning->text().contains(QStringLiteral("standing by")));
    QVERIFY(w.tab->text().contains(QStringLiteral("Standing by")));
    // An ordinary SSB filter is let through, and the narrowing still said.
    w.audio.setTxAudioPassband(50, 3300);
    QVERIFY(w.audio.clientClarityTxRuns());
    QVERIFY(w.warning->isHidden());
    QVERIFY(w.status->text().contains(QStringLiteral("3.3 kHz")));
    w.audio.setTxAudioPassband(100, sent.highHz);
    QVERIFY(!w.status->text().contains(QStringLiteral("filter")));
}

void TxAetherVoiceUiTest::wideWeightsFollowTheFilter()
{
    Window w;
    QVERIFY(w.complete());
    w.box->click();
    QCOMPARE(w.audio.loadClientClarityData(
                 QStringLiteral(AETHER_SOURCE_DIR "/tests/fixtures/clarity/small.bin")),
             AudioEngine::ClarityData::Ready);  // one band, whatever ships
    w.audio.setTxAudioPassband(50, 6000);
    QVERIFY(!w.audio.clientClarityTxRuns());
    QCOMPARE(w.audio.loadClientClarityData(
                 QStringLiteral(AETHER_SOURCE_DIR "/tests/fixtures/clarity/wide.bin")),
             AudioEngine::ClarityData::Ready);
    w.audio.setTxAudioPassband(50, 6001);
    QVERIFY(w.audio.clientClarityTxRuns());
    QVERIFY(w.warning->isHidden());
    QVERIFY(w.status->text().contains(QStringLiteral("165–5921 Hz")));
    w.strip.show();
    const QImage full = w.amount->grab().toImage();
    w.audio.setTxAudioPassband(100, 2900);
    QVERIFY(w.status->text().contains(QStringLiteral("215–2820 Hz")));
    QVERIFY(w.amount->grab().toImage() != full);  // the scale moved
    w.audio.setTxAudioPassband(50, 8000);
    QVERIFY(!w.audio.clientClarityTxRuns());
    QVERIFY(w.warning->text().contains(QStringLiteral("6 kHz")));
}

void TxAetherVoiceUiTest::theRowShowsStateAndAmount()
{
    Window w;
    QVERIFY(w.complete());
    QVERIFY(w.tab->text().contains(QStringLiteral("Off")));
    w.box->click();
    w.amount->setValue(40);
    QVERIFY(w.tab->text().contains(QStringLiteral("On")));
    QVERIFY(w.tab->text().contains(QStringLiteral("40 %")));
    // Both lines fit.
    w.strip.show();
    QCoreApplication::processEvents();
    QVERIFY(w.tab->height() >= w.tab->sizeHint().height());
}

void TxAetherVoiceUiTest::theRowAndThePageSayWhatItDoes()
{
    Window w;
    QVERIFY(w.complete());
    auto* page = w.strip.findChild<QLabel*>(QStringLiteral("aetherVoicePurpose"));
    QVERIFY(page && !page->isHidden());
    QVERIFY(w.tab->text().startsWith(QStringLiteral("AetherVoice")));
    QVERIFY(page->text().contains(QStringLiteral("easier to copy through noise")));
    QCOMPARE(w.tab->toolTip(), page->text());
    QCOMPARE(w.tab->accessibleDescription(), page->text());
    // A reason for standing out takes the description, and gives it back.
    w.strip.setStageInUseByRadio(AetherialAudioStrip::AetherVoice, QStringLiteral("the radio does"));
    QCOMPARE(w.tab->accessibleDescription(), QStringLiteral("the radio does"));
    w.strip.setStageInUseByRadio(AetherialAudioStrip::AetherVoice, QString());
    QCOMPARE(w.tab->accessibleDescription(), page->text());

    // The exciter page wears its plain name.
    const auto marks = w.strip.findChildren<PooDooLogo*>();
    QCOMPARE(marks.size(), 1);
    QCOMPARE(marks.first()->wordmark(), QStringLiteral("Exciter"));
}

void TxAetherVoiceUiTest::theDialIsAMouseAndWheelSlider()
{
    Dial d;
    d.dial.show();
    // Straight above the center the arc is half way.
    const QImage before = d.picture();
    int top = 0;
    while (top < 60 && d.dial.value() == 75) {
        QTest::mouseClick(&d.dial, Qt::LeftButton, {}, QPoint(240, ++top));
    }
    QCOMPARE(d.dial.value(), 50);
    QVERIFY(d.picture() != before);
    // The field inside is a view, not a control.
    QTest::mouseClick(&d.dial, Qt::LeftButton, {}, QPoint(200, 190));
    QCOMPARE(d.dial.value(), 50);

    QWheelEvent wheel(QPointF(240, 150), QPointF(240, 150), {}, QPoint(0, 120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&d.dial, &wheel);
    QCOMPARE(d.dial.value(), 51);
}

void TxAetherVoiceUiTest::theDialSpeaksItsValue()
{
    Dial d;
    auto* accessible = QAccessible::queryAccessibleInterface(&d.dial);
    QVERIFY(accessible);
    QCOMPARE(accessible->text(QAccessible::Value), QStringLiteral("75 percent, toward Pile-up"));
    d.dial.setValue(20);
    QCOMPARE(accessible->text(QAccessible::Value), QStringLiteral("20 percent, toward Natural"));
    accessible->actionInterface()->doAction(QAccessibleActionInterface::increaseAction());
    QCOMPARE(d.dial.value(), 21);
}

void TxAetherVoiceUiTest::theDialHasATimerOnlyWhileVisibleAndRunning()
{
    Dial d;
    d.dial.show();
    QVERIFY(QTest::qWaitForWindowExposed(&d.dial));
    QVERIFY(!d.dial.isPolling());  // not running
    d.dial.setRunning(true);
    QVERIFY(d.dial.isPolling());
    QVERIFY(!d.dial.isAnimating());
    d.frames(5, true);
    QVERIFY(d.dial.isAnimating());
    d.dial.hide();
    QVERIFY(!d.dial.isPolling());
    d.dial.show();
    QVERIFY(d.dial.isPolling());
    d.dial.setRunning(false);
    QVERIFY(!d.dial.isPolling());

    // And the page takes "running" from the stage.
    Window w;
    QVERIFY(w.complete());
    auto* dial = qobject_cast<AetherVoiceDial*>(w.amount);
    QVERIFY(dial);
    w.tab->click();
    w.strip.show();
    QVERIFY(!dial->isPolling());
    w.box->click();
    QVERIFY(dial->isPolling());
    w.audio.setTxVoiceMode(false);
    QVERIFY(!dial->isPolling());
    w.audio.setTxVoiceMode(true);
    QVERIFY(dial->isPolling());
}

void TxAetherVoiceUiTest::theDialMovesOnlyWithSpeech()
{
    Dial d;
    d.dial.show();
    QVERIFY(QTest::qWaitForWindowExposed(&d.dial));
    d.dial.setRunning(true);
    const QImage rest = d.picture();
    d.frames(10, false);
    QCOMPARE(d.picture(), rest);
    d.frames(10, true);
    const QImage speaking = d.picture();
    QVERIFY(speaking != rest);

    // The stage stops running hops: the picture settles and painting ends.
    for (int i = 0; i < 120; ++i) {
        d.now += AetherVoiceDial::kFrameMs;
        d.dial.frame(d.now);
    }
    QVERIFY(!d.dial.isAnimating());
    QCOMPARE(d.picture(), rest);

    d.dial.setRunning(false);
    QVERIFY(d.picture() != rest);  // dormant looks different
}

void TxAetherVoiceUiTest::reducedMotionShowsReadingsWithoutTrails()
{
    Dial d;
    d.dial.setMotionPreference(Qt::MotionPreference::ReducedMotion);
    d.dial.setRunning(true);
    const QImage rest = d.picture();
    d.frames(1, true);
    const QImage first = d.picture();
    QVERIFY(first != rest);
    // The first reading is the whole reading, and leaves nothing behind.
    d.frames(30, true);
    QCOMPARE(d.picture(), first);
}

void TxAetherVoiceUiTest::theDialTakesAnyBandLayout_data()
{
    QTest::addColumn<int>("bands");
    QTest::addColumn<int>("highHz");
    QTest::newRow("24 to 2.4 kHz") << 24 << 2400;
    QTest::newRow("34 to 4 kHz") << 34 << 4000;
    QTest::newRow("40 to 6 kHz") << 40 << 6000;
    QTest::newRow("the most there can be") << ClarityLive::kMaxBands << 6000;
}

void TxAetherVoiceUiTest::theDialTakesAnyBandLayout()
{
    QFETCH(int, bands);
    QFETCH(int, highHz);
    Dial usual;
    Dial d(bands, highHz);
    for (Dial* x : {&usual, &d}) {
        x->dial.setRunning(true);
        x->frames(20, true);
    }
    QVERIFY(d.picture() != usual.picture());
    // Every band shows: moving only the last one changes the picture.
    d.dial.setMotionPreference(Qt::MotionPreference::ReducedMotion);
    d.frames(1, true);
    const QImage before = d.picture();
    d.live.gainDb[static_cast<std::size_t>(bands - 2)] += 12.0f;
    d.frames(1, true);
    QVERIFY(d.picture() != before);
    const QByteArray shots = qgetenv("AETHER_VOICE_SHOTS");
    if (!shots.isEmpty()) {
        before.save(QStringLiteral("%1/bands-%2.png").arg(QString::fromLocal8Bit(shots)).arg(bands));
    }
}

void TxAetherVoiceUiTest::theDialFollowsABandChange()
{
    // From 23 bands to 34 under way, and back: at once what a dial that never
    // had the others shows, with no ribbon or trail left on the old pitches.
    for (const auto& [from, to] : {std::pair{23, 34}, std::pair{34, 23}}) {
        Dial moved(from, from == 34 ? 6000 : 2820);
        Dial fresh(to, to == 34 ? 6000 : 2820);
        for (Dial* d : {&moved, &fresh}) {
            d->dial.setRunning(true);
            d->frames(40, true);
        }
        moved.live = fresh.live;
        moved.frames(1, true);
        fresh.dial.setMotionPreference(Qt::MotionPreference::NoPreference);  // drops the trail
        fresh.frames(1, true);
        QCOMPARE(moved.picture(), fresh.picture());
    }
}

// MainWindow needs a radio, so these are read from its source: that the calls
// are there, not that they run.
void TxAetherVoiceUiTest::mainWindowFeedsIt()
{
    const auto source = [](const char* path) {
        QFile file(QStringLiteral(AETHER_SOURCE_DIR) + QLatin1String(path));
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).simplified()
                                              : QString();
    };
    const QString main = source("/src/gui/MainWindow.cpp");
    QVERIFY(main.contains(QStringLiteral("m_audio->setTxVoiceMode(txAetherVoiceAllowed( txMode,")));
    QVERIFY(main.contains(QStringLiteral(
        "setVoiceTailGetter( [this] { return m_audio ? m_audio->clientClarityTxTailMs() : 0; })")));
    QVERIFY(main.contains(QStringLiteral(
        "&AetherialAudioStrip::radioProcessorOffRequested, this, [this] { "
        "if (m_radioModel.isConnected()) { "
        "m_radioModel.transmitModel().setSpeechProcessorEnable(false); }")));
    const QString session = source("/src/gui/MainWindow_Session.cpp");
    QVERIFY(session.contains(QStringLiteral("m_audio->setTxMicHeld(muted)")));
    const QString dsp = source("/src/gui/MainWindow_DspApplets.cpp");
    QVERIFY(dsp.contains(QStringLiteral("m_audio->clientClarityTxRuns() ? kTxClarityMask")));
    QVERIFY(dsp.contains(QStringLiteral("m_aetherialStrip->setRadioVoiceStages(")));
    QVERIFY(dsp.contains(QStringLiteral("m_audio->setTxAudioPassband(")));
    QVERIFY(dsp.contains(QStringLiteral("setStageInUseByRadio(AetherialAudioStrip::AetherVoice")));
}

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("tx-aether-voice-ui"));
    if (!settings.isValid()) { return 1; }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    TxAetherVoiceUiTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tx_aether_voice_ui_test.moc"
