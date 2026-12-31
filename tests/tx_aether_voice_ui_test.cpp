// AetherTX's AetherVoice control, through the real window: the shipped data
// file loads, the tab checkbox and the slider change the stage by mouse,
// keyboard and accessibility, the row is fixed ahead of Final Output, and
// everything that keeps the stage from working as intended is said in words.
// No radio, no audio device, isolated settings.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientComp.h"
#include "core/TxProcessingPolicy.h"
#include "gui/AetherialAudioStrip.h"
#include "gui/AetherVoiceDial.h"
#include "gui/ClientCompKnob.h"
#include "gui/ClientCompMeter.h"
#include "gui/StageTabBar.h"
#include "gui/StripAetherVoicePanel.h"
#include "gui/StripCompPanel.h"
#include "models/TransmitModel.h"

#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QFile>
#include <QLabel>
#include <QMap>
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#include <QToolTip>
#include <QWindow>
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
    void theRowLooksLikeEveryOther();
    void theMultibandIsLaidOutAsTheCompressor();
    void theRowIsNotPartOfTheChainOrder();
    void warnsAboutWhatTheRadioDoesAfterIt();
    void turnsTheRadiosProcessorOffOnlyWhenAsked();
    void saysWhenTheModeKeepsItOut();
    void missingDataLocksTheControlAndSaysWhy();
    void phaseIsDimmedWhileAetherVoiceRuns();
    void saysWhenTheRadioCompresses();
    void aWideFilterKeepsItOutAndSaysSo();
    void theBandFollowsTheFilter();
    void theModesMoveTheLowEdge();
    void everyRowFitsTheSmallestWindow();
    void theDialIsAMouseAndWheelSlider();
    void theDialSpeaksItsValue();
    void theDialShowsTheFirstWordAfterASilence();
    void theDialHasATimerOnlyWhileVisibleAndRunning();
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

// Six knobs and the output meter, pixel for pixel where the Compressor has its.
void TxAetherVoiceUiTest::theMultibandIsLaidOutAsTheCompressor()
{
    AudioEngine audio;
    AetherialAudioStrip strip(&audio);
    strip.show();
    const auto placed = [&strip](const char* tab) {
        strip.findChild<QPushButton*>(QString::fromLatin1(tab))->click();
        QCoreApplication::processEvents();
        QMap<int, QRect> knobs;
        for (const auto* knob : strip.findChildren<ClientCompKnob*>()) {
            if (knob->isVisible()) {
                const QPoint at = knob->mapTo(&strip, QPoint());
                knobs.insert(at.x(), QRect(at, knob->size()));
            }
        }
        QList<QRect> all = knobs.values();
        for (const auto* meter : strip.findChildren<ClientCompMeter*>()) {
            if (meter->isVisible() && meter->makeupControlEnabled()) {
                all << QRect(meter->mapTo(&strip, QPoint()), meter->size());
            }
        }
        return all;
    };
    for (const QSize size : {QSize(600, 400), QSize(720, 480), QSize(1100, 760)}) {
        for (const QString& notice : {QString(), QStringLiteral("PC Audio is off.")}) {
            strip.setAudioPathNotice(notice, true);
            strip.resize(size);
            QCoreApplication::processEvents();
            QCOMPARE(strip.size(), size);
            const QList<QRect> as = placed("aetherTxTabCompressor");
            QCOMPARE(as.size(), 7);
            QCOMPARE(placed("aetherTxTabMultiband"), as);
        }
    }
}


// One line and the same height, whether it is on or off; the percentage is in
// the tooltip and for a screen reader.
void TxAetherVoiceUiTest::theRowLooksLikeEveryOther()
{
    Window w;
    QVERIFY(w.complete());
    w.strip.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w.strip));
    auto* other = w.strip.findChild<QPushButton*>(QStringLiteral("aetherTxTabReverb"));
    auto* otherBox = w.strip.findChild<QCheckBox*>(QStringLiteral("aetherTxEnableReverb"));
    QVERIFY(other && otherBox);
    const auto boxInRow = [](const QWidget* box, const QWidget* tab) {
        return box->mapToGlobal(QPoint()) - tab->mapToGlobal(QPoint());
    };
    for (const int percent : {75, 100}) {
        w.audio.setClientClarityTxPercent(percent);
        for (int i = 0; i < 2; ++i) {
            w.box->click();
            QApplication::processEvents();
            QCOMPARE(w.tab->text(), QStringLiteral("AetherVoice"));
            QCOMPARE(w.tab->size(), other->size());
            QCOMPARE(boxInRow(w.box, w.tab), boxInRow(otherBox, other));
            const QString said = QStringLiteral("%1 %").arg(percent);
            QVERIFY(w.tab->toolTip().contains(said));
            QVERIFY(w.tab->accessibleDescription().contains(said));
        }
    }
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
    QCOMPARE(w.warning->accessibleDescription(), w.warning->text());

    w.strip.setRadioVoiceStages(QString(), QString());
    // A narrower filter is a remark, not a warning.
    QVERIFY(w.warning->isHidden());
    QVERIFY(w.status->text().contains(QStringLiteral("300–2700 Hz")));
    const AudioEngine::AudioBand sent = w.audio.clientClarityTxBand();
    w.audio.setTxAudioPassband(sent.lowHz, sent.highHz);
    QVERIFY(!w.status->text().contains(QStringLiteral("filter")));
    w.audio.setTxAudioPassband(sent.lowHz, sent.highHz - 50);
    QVERIFY(w.status->text().contains(QStringLiteral("filter")));
    w.audio.setTxAudioPassband(0, 0);  // unknown
    QVERIFY(!w.status->text().contains(QStringLiteral("filter")));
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

void TxAetherVoiceUiTest::phaseIsDimmedWhileAetherVoiceRuns()
{
    Window w;
    QVERIFY(w.complete());
    ClientComp& dsp = *w.audio.clientCompTx();
    dsp.setPhaseRotatorStages(4);
    dsp.setEnabled(true);
    auto* tab = w.strip.findChild<QPushButton*>(QStringLiteral("aetherTxTabCompressor"));
    auto* notice = w.strip.findChild<QLabel*>(QStringLiteral("aetherTxStageOwnerNotice"));
    auto* panel = w.strip.findChild<StripCompPanel*>();
    QVERIFY(tab && notice && panel);
    ClientCompKnob* phase = nullptr;
    ClientCompKnob* drive = nullptr;
    for (ClientCompKnob* knob : panel->findChildren<ClientCompKnob*>()) {
        if (knob->accessibleName() == QStringLiteral("Phase")) phase = knob;
        if (knob->accessibleName() == QStringLiteral("Drive")) drive = knob;
    }
    QVERIFY(phase && drive);
    w.strip.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w.strip));
    const QString tip = phase->toolTip();
    const QString keys = phase->accessibleDescription();
    QVERIFY(!keys.isEmpty());
    const QString why = QStringLiteral("AetherVoice does this job while it is on. Your setting is kept.");

    // Switched on from another page, then this one opened.
    w.box->click();
    QVERIFY(w.audio.clientClarityTxRuns());
    tab->click();
    QTRY_VERIFY(phase->isVisible());
    QVERIFY(!phase->isEnabled() && drive->isEnabled());
    QCOMPARE(phase->toolTip(), why);
    QAccessibleInterface* a11y = QAccessible::queryAccessibleInterface(phase);
    QVERIFY(a11y && a11y->state().disabled);
    QCOMPARE(a11y->text(QAccessible::Description), why);
    QTRY_COMPARE(a11y->text(QAccessible::Value), QStringLiteral("4 stg"));
    QCOMPARE(dsp.phaseRotatorStages(), 4);
    QVERIFY(notice->isHidden());

    // The tooltip opens over the ring and over its number.
    QWindow* window = w.strip.windowHandle();
    for (const QPoint at : {phase->rect().center(), QPoint(phase->width() / 2, phase->height() - 6)}) {
        QToolTip::hideText();
        QTest::mouseMove(window, drive->mapTo(&w.strip, drive->rect().center()));
        QTest::mouseMove(window, phase->mapTo(&w.strip, at));
        QTRY_COMPARE_WITH_TIMEOUT(QToolTip::text(), why, 3000);
    }
    QToolTip::hideText();

    // Dimmed: none of the light that Drive has.
    QCoreApplication::processEvents();
    const auto brightest = [](QWidget* knob) {
        const QImage shot = knob->grab().toImage();
        double most = 0.0;
        for (int y = 0; y < shot.height(); ++y) {
            for (int x = 0; x < shot.width(); ++x) {
                most = std::max(most, static_cast<double>(shot.pixelColor(x, y).lightnessF()));
            }
        }
        return most;
    };
    const double dimmed = brightest(phase);

    // The mode that keeps AetherVoice out gives Phase back, with the page open.
    w.audio.setTxVoiceMode(false);
    QTRY_VERIFY(phase->isEnabled());
    w.audio.setTxVoiceMode(true);
    QTRY_VERIFY(!phase->isEnabled());
    // So does a radio that holds the compression to the end of the over.
    w.audio.setTxRadioHeldFunctions(1u << txIndex(TxVoiceFunction::Compressor));
    QTRY_VERIFY(phase->isEnabled());
    w.audio.setTxRadioHeldFunctions(0);
    QTRY_VERIFY(!phase->isEnabled());
    w.box->click();
    QVERIFY(phase->isEnabled());
    QCOMPARE(phase->toolTip(), tip);
    QCOMPARE(phase->accessibleDescription(), keys);
    QVERIFY(brightest(phase) > dimmed + 0.1);
    QCOMPARE(dsp.phaseRotatorStages(), 4);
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
    w.audio.setTxAudioPassband(50, 8000);
    // Before it is switched on, the page already names the limit.
    QVERIFY(w.status->text().contains(QStringLiteral("limits transmit audio to 6 kHz")));
    w.box->click();
    QVERIFY(!w.audio.clientClarityTxRuns());
    QVERIFY(w.audio.clientClarityTxEnabled());
    QVERIFY(!w.warning->isHidden());
    QVERIFY(w.warning->text().contains(QStringLiteral("8 kHz")));
    QVERIFY(w.warning->text().contains(QStringLiteral("standing by")));
    QVERIFY(w.tab->text().contains(QStringLiteral("Standing by")));
    QVERIFY(w.tab->accessibleDescription().contains(QStringLiteral("8 kHz")));
    // A little too wide is let through, and the narrowing still said.
    w.audio.setTxAudioPassband(50, 6500);
    QVERIFY(w.audio.clientClarityTxRuns());
    QVERIFY(w.warning->isHidden());
    QVERIFY(w.status->text().contains(QStringLiteral("6.5 kHz")));
    w.audio.setTxAudioPassband(100, 2900);
    QVERIFY(!w.status->text().contains(QStringLiteral("filter")));
}

void TxAetherVoiceUiTest::theBandFollowsTheFilter()
{
    Window w;
    QVERIFY(w.complete());
    w.box->click();
    w.audio.setTxAudioPassband(50, 6001);
    QVERIFY(w.audio.clientClarityTxRuns());
    QVERIFY(w.warning->isHidden());
    QVERIFY(w.status->text().contains(QStringLiteral("165–5921 Hz")));
    w.audio.setTxAudioPassband(100, 2900);
    QVERIFY(w.status->text().contains(QStringLiteral("215–2820 Hz")));
}

void TxAetherVoiceUiTest::theModesMoveTheLowEdge()
{
    Window w;
    QVERIFY(w.complete());
    w.box->click();
    w.audio.setTxAudioPassband(50, 3000);
    const auto button = [&w](const char* name) {
        return w.strip.findChild<QPushButton*>(QLatin1String(name));
    };
    QPushButton* contest = button("aetherVoiceModeContest");
    QPushButton* dx = button("aetherVoiceModeDx");
    QPushButton* ragChew = button("aetherVoiceModeRagChew");
    QVERIFY(contest && dx && ragChew);
    QVERIFY(contest->isChecked());
    QVERIFY(w.status->text().contains(QStringLiteral("165–2920 Hz")));
    dx->click();
    QVERIFY(w.status->text().contains(QStringLiteral("100–2920 Hz")));
    ragChew->click();
    QVERIFY(w.status->text().contains(QStringLiteral("50–2920 Hz")));
    QVERIFY(ragChew->isChecked() && !dx->isChecked() && !contest->isChecked());
    QCOMPARE(w.amount->value(), 20);
    w.amount->setValue(25);
    dx->click();
    QCOMPARE(w.amount->value(), 33);
    ragChew->click();
    QCOMPARE(w.amount->value(), 25);  // each keeps its own
    // From elsewhere, as a profile does.
    w.audio.setClientClarityTxMode(AudioEngine::VoiceMode::Contest);
    QVERIFY(contest->isChecked() && !ragChew->isChecked());
    QCOMPARE(w.amount->value(), 75);
    // Everything has its room in the smallest window.
    w.tab->click();
    w.strip.show();
    w.strip.resize(w.strip.minimumSize());
    QTest::qWait(50);
    QVERIFY(dx->width() >= dx->fontMetrics().horizontalAdvance(dx->text()) + 8);
    QVERIFY(dx->height() >= dx->fontMetrics().height());
    QVERIFY(dx->mapTo(&w.strip, QPoint(0, dx->height())).y()
            <= w.amount->mapTo(&w.strip, QPoint()).y());
}

// The stages, one more to come, and the footer stand one below the other
// inside the column, each tall enough for its text. With the audio path notice
// over the page, and with stages that the radio runs, there is less room.
void TxAetherVoiceUiTest::everyRowFitsTheSmallestWindow()
{
    Window w;
    auto* bar = w.strip.findChild<StageTabBar*>();
    QVERIFY(bar);
    w.strip.show();
    const auto overlaps = [&]() -> QString {
        for (int i = 0; i < 5; ++i) QApplication::processEvents();
        QMap<int, QPushButton*> rows;  // by their top; two may share a line
        for (auto* button : bar->findChildren<QPushButton*>()) {
            rows.insert(button->mapTo(bar, QPoint()).y(), button);
        }
        int below = 0;
        for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
            const QPushButton* b = it.value();
            const int lines = 1 + static_cast<int>(b->text().count(QLatin1Char('\n')));
            const int textHeight = b->text().size() == 1  // the gear
                ? b->fontMetrics().tightBoundingRect(b->text()).height()
                : lines * b->fontMetrics().height();
            if (it.key() < below || b->height() < textHeight) {
                return QStringLiteral("%1 at %2, %3 high, after %4; its text takes %5")
                    .arg(b->objectName()).arg(it.key()).arg(b->height()).arg(below).arg(textHeight);
            }
            below = it.key() + b->height();
        }
        auto* mic = w.strip.findChild<QLabel*>(QStringLiteral("aetherTxMicIndicator"))->parentWidget();
        const int micTop = mic->mapTo(bar, QPoint()).y();
        const auto above = std::prev(rows.lowerBound(micTop));
        if (above.key() + above.value()->height() > micTop
            || micTop + mic->height() > std::next(above).key()) {
            return QStringLiteral("MIC and TX");
        }
        return below <= bar->height() ? QString() : QStringLiteral("the column");
    };
    w.strip.resize(720, 480);
    QCOMPARE(overlaps(), QString());
    w.strip.resize(w.strip.minimumSize());
    QCOMPARE(w.strip.size(), QSize(600, 400));
    QCOMPARE(overlaps(), QString());
    const int before = bar->findChild<QPushButton*>(QStringLiteral("aetherTxTabTube"))->height();
    bar->addStage(99, QStringLiteral("Linearity"), false);
    bar->refreshFromHost();
    QCOMPARE(overlaps(), QString());
    // Its room was kept, so nothing else moves when it comes.
    QCOMPARE(bar->findChild<QPushButton*>(QStringLiteral("aetherTxTabTube"))->height(), before);
    w.strip.setAudioPathNotice(QStringLiteral("PC Audio is off. A radio mic bypasses AetherTX; "
                                              "use a computer mic."), true);
    QCOMPARE(overlaps(), QString());
    w.strip.setAudioPathNotice({}, false);
    for (const auto stage : {AetherialAudioStrip::Comp, AetherialAudioStrip::Cfc}) {
        w.strip.setStageInUseByRadio(stage, QStringLiteral("The radio runs it."));
    }
    QCOMPARE(overlaps(), QString());
    // Large again, the rows are as high as AetherRX's.
    w.strip.resize(1100, 900);
    QCOMPARE(overlaps(), QString());
    QCOMPARE(bar->findChild<QPushButton*>(QStringLiteral("aetherTxTabTube"))->height(), 30);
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

void TxAetherVoiceUiTest::theDialShowsTheFirstWordAfterASilence()
{
    // Of two dials at the same reading, the one that rested shows it as the
    // one that never stopped.
    Dial d;
    Dial busy;
    for (Dial* each : {&d, &busy}) {
        each->dial.setMotionPreference(Qt::MotionPreference::NoPreference);
        each->dial.show();
        QVERIFY(QTest::qWaitForWindowExposed(&each->dial));
        each->dial.setRunning(true);
    }
    d.frames(300, false);
    QVERIFY(!d.dial.isAnimating());
    const auto* timer = d.dial.findChild<QTimer*>();
    QVERIFY(timer && timer->interval() <= 50);
    const QImage rest = d.picture();
    d.frames(1, true);
    QVERIFY(d.dial.isAnimating());
    QVERIFY(d.picture() != rest);
    busy.dial.setMotionPreference(Qt::MotionPreference::ReducedMotion);  // no glide at all
    busy.frames(1, true);
    const auto light = [](const QImage& image) {
        qint64 sum = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                sum += image.pixelColor(x, y).lightness();
            }
        }
        return sum;
    };
    QVERIFY(light(d.picture()) * 100 >= light(busy.picture()) * 98);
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
        "setVoiceTailGetter( [this] { return m_audio ? m_audio->txVoiceTailMs() : 0; })")));
    QVERIFY(main.contains(QStringLiteral(
        "&AetherialAudioStrip::radioProcessorOffRequested, this, [this] { "
        "if (m_radioModel.isConnected()) { "
        "m_radioModel.transmitModel().setSpeechProcessorEnable(false); }")));
    const QString session = source("/src/gui/MainWindow_Session.cpp");
    QVERIFY(session.contains(QStringLiteral("m_audio->setTxMicHeld(muted)")));
    const QString dsp = source("/src/gui/MainWindow_DspApplets.cpp");
    QVERIFY(dsp.contains(QStringLiteral("aetherVoice ? kTxClarityMask")));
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
