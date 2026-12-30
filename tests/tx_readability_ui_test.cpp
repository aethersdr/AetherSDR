// AetherTX's Readability control, through the real window: the shipped data
// file loads, the tab checkbox and the slider change the stage by mouse,
// keyboard and accessibility, the row is fixed ahead of Final Output, and
// everything that keeps the stage from working as intended is said in words.
// No radio, no audio device, isolated settings.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientComp.h"
#include "gui/AetherialAudioStrip.h"
#include "gui/StageTabBar.h"
#include "gui/StripReadabilityPanel.h"

#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QtTest>

using namespace AetherSDR;

namespace {

struct Window {
    AudioEngine audio;
    AetherialAudioStrip strip{&audio};
    QCheckBox* box{strip.findChild<QCheckBox*>(QStringLiteral("aetherTxEnableReadability"))};
    QPushButton* tab{strip.findChild<QPushButton*>(QStringLiteral("aetherTxTabReadability"))};
    QSlider* amount{strip.findChild<QSlider*>(QStringLiteral("readabilityAmountSlider"))};
    QLabel* status{strip.findChild<QLabel*>(QStringLiteral("readabilityStatus"))};
    QLabel* warning{strip.findChild<QLabel*>(QStringLiteral("readabilityWarning"))};
    QLabel* guidance{strip.findChild<QLabel*>(QStringLiteral("readabilityGuidance"))};
    bool complete() const { return box && tab && amount && status && warning && guidance; }
    ~Window() { AppSettings::instance().remove(QStringLiteral("ClientClarityTx")); }
};

}  // namespace

class TxReadabilityUiTest : public QObject {
    Q_OBJECT

private slots:
    void theShippedDataFileRuns();
    void theCheckboxSwitchesTheStage();
    void theSliderSetsTheAmount();
    void theRowIsNotPartOfTheChainOrder();
    void warnsAboutWhatTheRadioDoesAfterIt();
    void saysWhenTheModeKeepsItOut();
    void missingDataLocksTheControlAndSaysWhy();
    void theCompressorSaysItsPhaseStandsBy();
    void saysWhenTheRadioCompresses();
    void mainWindowFeedsIt();
};

void TxReadabilityUiTest::theShippedDataFileRuns()
{
    AudioEngine audio;
    QCOMPARE(audio.clientClarityTxData(), AudioEngine::ClarityData::Ready);
    QVERIFY(audio.clientClarityTxDelayMs() > 0.0);
    QVERIFY(audio.clientClarityTxDelayMs() < 100.0);
}

void TxReadabilityUiTest::theCheckboxSwitchesTheStage()
{
    Window w;
    QVERIFY(w.complete());
    QVERIFY(!w.box->isChecked());
    QVERIFY(w.status->text().startsWith(QStringLiteral("Off.")));
    w.box->click();
    QVERIFY(w.audio.clientClarityTxRuns());
    QVERIFY(w.status->text().startsWith(QStringLiteral("On. Sends 200")));
    QVERIFY(w.warning->isHidden());
    w.box->click();
    QVERIFY(!w.audio.clientClarityTxEnabled());
}

void TxReadabilityUiTest::theSliderSetsTheAmount()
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
    QVERIFY(accessible->text(QAccessible::Name).contains(QStringLiteral("Readability")));
    accessible->valueInterface()->setCurrentValue(50);
    QCOMPARE(w.audio.clientClarityTxPercent(), 50);

    // A profile load or BYPASS moves the control, not the other way round.
    w.audio.setClientClarityTxPercent(20);
    QCOMPARE(w.amount->value(), 20);

    const QByteArray shot = qgetenv("READABILITY_SCREENSHOT");
    if (!shot.isEmpty()) {
        w.audio.setClientClarityTxPercent(75);
        w.audio.setClientClarityTxEnabled(true);
        w.strip.setTxFilterCutoffs(100, 2900);
        QCoreApplication::processEvents();
        QVERIFY(w.strip.grab().save(QString::fromLocal8Bit(shot)));
        w.strip.setTxFilterCutoffs(300, 2700);
        w.strip.setRadioVoiceStages(QStringLiteral("PROC"), QStringLiteral("Phone/CW"));
        QCoreApplication::processEvents();
        QVERIFY(w.strip.grab().save(QString::fromLocal8Bit(shot + "-warning.png")));
    }
}

void TxReadabilityUiTest::theRowIsNotPartOfTheChainOrder()
{
    Window w;
    QVERIFY(w.complete());
    QVERIFY(w.strip.findChild<QWidget*>(QStringLiteral("aetherTxGripReverb")));
    QVERIFY(!w.strip.findChild<QWidget*>(QStringLiteral("aetherTxGripReadability")));
    const auto before = w.audio.txChainStages();
    w.box->click();
    QCOMPARE(w.audio.txChainStages(), before);
    QCOMPARE(static_cast<int>(AetherialAudioStrip::Readability) + 1,
             static_cast<int>(AetherialAudioStrip::Output));
}

void TxReadabilityUiTest::warnsAboutWhatTheRadioDoesAfterIt()
{
    Window w;
    QVERIFY(w.complete());
    w.strip.setTxFilterCutoffs(300, 2700);
    w.strip.setRadioVoiceStages(QStringLiteral("PROC"), QStringLiteral("Phone/CW"));
    QVERIFY(w.warning->isHidden());  // switched off, nothing to warn about
    w.box->click();
    QVERIFY(!w.warning->isHidden());
    QVERIFY(w.warning->text().contains(QStringLiteral("PROC")));
    QVERIFY(w.warning->text().contains(QStringLiteral("300")));
    QCOMPARE(w.warning->accessibleDescription(), w.warning->text());

    w.strip.setRadioVoiceStages(QString(), QString());
    QVERIFY(!w.warning->text().contains(QStringLiteral("PROC")));
    w.strip.setTxFilterCutoffs(200, 2850);
    QVERIFY(w.warning->isHidden());
    w.strip.setTxFilterCutoffs(200, 2800);
    QVERIFY(!w.warning->isHidden());
    w.strip.setTxFilterCutoffs(0, 0);  // unknown
    QVERIFY(w.warning->isHidden());
}

void TxReadabilityUiTest::saysWhenTheModeKeepsItOut()
{
    Window w;
    QVERIFY(w.complete());
    w.box->click();
    w.audio.setTxVoiceMode(false);
    QVERIFY(w.status->text().startsWith(QStringLiteral("Standing by")));
    QVERIFY(w.box->isChecked());
    w.audio.setTxVoiceMode(true);
    QVERIFY(w.status->text().startsWith(QStringLiteral("On.")));
}

void TxReadabilityUiTest::missingDataLocksTheControlAndSaysWhy()
{
    Window w;
    QVERIFY(w.complete());
    // A second engine whose data never loaded, as a broken package leaves it.
    AudioEngine audio;
    audio.setClientClarityTxEnabled(true);
    QCOMPARE(audio.loadClientClarityData(QStringLiteral(":/clarity/none.bin")),
             AudioEngine::ClarityData::Missing);
    AetherialAudioStrip strip(&audio);
    auto* box = strip.findChild<QCheckBox*>(QStringLiteral("aetherTxEnableReadability"));
    auto* tab = strip.findChild<QPushButton*>(QStringLiteral("aetherTxTabReadability"));
    auto* amount = strip.findChild<QSlider*>(QStringLiteral("readabilityAmountSlider"));
    auto* warning = strip.findChild<QLabel*>(QStringLiteral("readabilityWarning"));
    QVERIFY(box && tab && amount && warning);
    QVERIFY(!box->isEnabled());
    QVERIFY(!box->isChecked());
    QVERIFY(!amount->isEnabled());
    QVERIFY(tab->text().contains(QStringLiteral("Not available")));
    QVERIFY(!warning->isHidden());
    QVERIFY(warning->text().contains(QStringLiteral("missing")));
    QCOMPARE(amount->accessibleDescription(), warning->text());
}

void TxReadabilityUiTest::theCompressorSaysItsPhaseStandsBy()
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

void TxReadabilityUiTest::saysWhenTheRadioCompresses()
{
    Window w;
    QVERIFY(w.complete());
    w.strip.setStageInUseByRadio(AetherialAudioStrip::Readability, QStringLiteral("COMP is on."));
    QVERIFY(w.tab->text().contains(QStringLiteral("In use by the radio")));
    QVERIFY(w.box->isEnabled());
    w.tab->click();
    QCOMPARE(w.strip.stageOwnerNotice(), QStringLiteral("COMP is on."));
}

// MainWindow needs a radio, so these are read from its source: that the calls
// are there, not that they run.
void TxReadabilityUiTest::mainWindowFeedsIt()
{
    const auto source = [](const char* path) {
        QFile file(QStringLiteral(AETHER_SOURCE_DIR) + QLatin1String(path));
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).simplified()
                                              : QString();
    };
    const QString main = source("/src/gui/MainWindow.cpp");
    QVERIFY(main.contains(QStringLiteral("m_audio->setTxVoiceMode(txReadabilityAllowed( txMode,")));
    const QString dsp = source("/src/gui/MainWindow_DspApplets.cpp");
    QVERIFY(dsp.contains(QStringLiteral("m_audio->clientClarityTxRuns() ? kTxClarityMask")));
    QVERIFY(dsp.contains(QStringLiteral("m_aetherialStrip->setRadioVoiceStages(")));
    QVERIFY(dsp.contains(QStringLiteral("setStageInUseByRadio(AetherialAudioStrip::Readability")));
}

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("tx-readability-ui"));
    if (!settings.isValid()) { return 1; }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    TxReadabilityUiTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tx_readability_ui_test.moc"
