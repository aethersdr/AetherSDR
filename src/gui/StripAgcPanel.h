#pragma once

#include "core/AgcTCalibrator.h"

#include <QMetaObject>
#include <QPointer>
#include <QVariantList>
#include <QWidget>

#include <vector>

class QLabel;
class QPushButton;
class QStackedWidget;
class QTimer;

namespace AetherSDR {

class AetherAgcController;
class AetherAgcView;
class AgcKneeView;
class AudioEngine;
class LightKnob;
class RadioModel;
class SliceModel;

// AetherRX's AGC page: the active slice's AGC speed and AGC-T, and Find knee,
// which sweeps AGC-T (AgcTCalibrator) and keeps the knee it finds.
//
// Nobody confirms the result here, unlike in AgcCalibrationDialog. So the page
// refuses a sweep it could not trust (reasonNotToSweep()), and puts AGC-T back
// when one is interrupted, finds no knee, or heard a signal. The sweep measures
// AudioEngine::levelChanged: every audible slice, after noise reduction.
//
// Or AetherAGC in its place (AetherAgcController), which the page only shows
// and sets: it runs with the page closed.
class StripAgcPanel final : public QWidget {
    Q_OBJECT

public:
    explicit StripAgcPanel(AudioEngine* audio, QWidget* parent = nullptr);
    ~StripAgcPanel() override;

    void setRadio(RadioModel* radio);
    void setSlice(SliceModel* slice);  // the active one
    void setController(AetherAgcController* controller);

    // Why Find knee cannot run now; empty if it can.
    [[nodiscard]] QString reasonNotToSweep() const;
    [[nodiscard]] bool isSweeping() const { return m_calibrator.isRunning(); }
    // Ends a running sweep and puts AGC-T back.
    void stopSweep(const QString& why);

    // Reads the slice into the page.
    void refresh();

    [[nodiscard]] AgcTCalibrator& calibratorForTest() { return m_calibrator; }

protected:
    void showEvent(QShowEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    enum class Outcome { None, Found, NoKnee, Signal, NoAudio, Stopped };

    void findKnee();
    void sweepEnded();
    void finish(Outcome outcome);
    void noteSLevel(int sliceId, float dbm);
    void thresholdMoved(int value);
    void showStatus(const QString& reason);
    void nameChoices();
    [[nodiscard]] bool showsAetherAgc() const;
    void chooseAetherAgc(bool aether);
    void refreshAetherAgc();
    [[nodiscard]] float sLevelSpreadDb() const;
    [[nodiscard]] QVariantList heardWith() const;

    AudioEngine* m_audio{nullptr};
    QPointer<RadioModel> m_radio;
    QPointer<SliceModel> m_slice;
    AgcTCalibrator m_calibrator;
    QMetaObject::Connection m_level;

    // Of the last sweep.
    Outcome m_outcome{Outcome::None};
    QString m_stoppedBy;      // while it is being stopped
    QString m_stoppedDetail;  // as shown
    int m_before{0};
    int m_found{-1};
    double m_mhz{0.0};
    QVariantList m_heardWith;  // when the sweep began
    std::vector<float> m_sLevels;

    QPointer<AetherAgcController> m_controller;
    QPushButton* m_useRadio{nullptr};
    QPushButton* m_useAether{nullptr};
    std::vector<QPushButton*> m_speeds;        // the radio's
    std::vector<QPushButton*> m_aetherSpeeds;  // AetherAGC's
    QPushButton* m_beforeNr{nullptr};
    QPushButton* m_auto{nullptr};
    QPushButton* m_find{nullptr};
    QStackedWidget* m_pictures{nullptr};
    AgcKneeView* m_view{nullptr};
    AetherAgcView* m_levels{nullptr};
    LightKnob* m_threshold{nullptr};
    LightKnob* m_aetherThreshold{nullptr};
    QLabel* m_title{nullptr};
    QLabel* m_detail{nullptr};
    QTimer* m_tick{nullptr};
};

}  // namespace AetherSDR
