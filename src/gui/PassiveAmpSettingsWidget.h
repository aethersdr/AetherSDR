#pragma once

#include "models/PassiveAmpModel.h"

#include <QHash>
#include <QPointer>
#include <QVector>
#include <QWidget>

#include <functional>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace AetherSDR {

// "datasheet, not measured", "entered 2026-12-22", "measured 2026-12-22".
QString passiveAmpGainSourceText(const PassiveAmpGain& gain);
// The form's note while no preset or gain has been chosen.
QString passiveAmpNoGainText();

// The Peripherals form of a passive amplifier. Every edit is written to the
// model at once. A preset fills the fields; editing one of its figures turns
// the entry into Manual configuration, and an edited gain is recorded as entered by the user.
class PassiveAmpSettingsWidget : public QWidget {
    Q_OBJECT

public:
    PassiveAmpSettingsWidget(PassiveAmpModel* model, QVector<PassiveAmpPreset> presets,
                             QWidget* parent = nullptr);

    // The presets shipped in resources/passiveamp/presets.json.
    static QVector<PassiveAmpPreset> bundledPresets(QString* error = nullptr);

    QComboBox* presetCombo() const { return m_presetCombo; }
    QDoubleSpinBox* nominalSpin() const { return m_nominalSpin; }
    QDoubleSpinBox* maxOutputSpin() const { return m_maxOutputSpin; }
    QDoubleSpinBox* maxInputSpin() const { return m_maxInputSpin; }
    QCheckBox* limitDriveCheck() const { return m_limitDriveCheck; }
    QDoubleSpinBox* gainSpin() const { return m_gainSpin; }
    QDoubleSpinBox* bandGainSpin(const QString& band) const { return m_bandGain.value(band); }
    QCheckBox* bandCoveredCheck(const QString& band) const { return m_bandCovered.value(band); }
    QDoubleSpinBox* bandNominalSpin(const QString& band) const { return m_bandNominal.value(band); }
    QLineEdit* nameEdit() const { return m_nameEdit; }
    QLabel* radioLabel() const { return m_radioLabel; }
    QPushButton* bindRadioButton() const { return m_bindRadioButton; }
    QCheckBox* measureCheck() const { return m_measureCheck; }
    QSpinBox* feedbackAttSpin() const { return m_feedbackAttSpin; }
    QDoubleSpinBox* portLossSpin() const { return m_portLossSpin; }
    QDoubleSpinBox* couplingSpin() const { return m_couplingSpin; }
    QLabel* measureNote() const { return m_measureNote; }

    // Re-reads the model into the fields.
    void reload();

private:
    void choosePreset(int index);
    // Applies `edit` to the model's config; a preset figure turns it into Manual configuration.
    void editConfig(const std::function<void(PassiveAmpConfig&)>& edit, bool presetFigure);
    void updateNotes();
    void updateMeasure();
    const PassiveAmpPreset* presetById(const QString& id) const;

    QPointer<PassiveAmpModel> m_model;
    QVector<PassiveAmpPreset> m_presets;
    bool m_loading{false};

    QComboBox* m_presetCombo{nullptr};
    QLabel* m_provenanceLabel{nullptr};
    QLabel* m_radioLabel{nullptr};
    QPushButton* m_bindRadioButton{nullptr};
    QLineEdit* m_nameEdit{nullptr};
    QDoubleSpinBox* m_nominalSpin{nullptr};
    QDoubleSpinBox* m_maxOutputSpin{nullptr};
    QDoubleSpinBox* m_maxInputSpin{nullptr};
    QCheckBox* m_limitDriveCheck{nullptr};
    QDoubleSpinBox* m_gainSpin{nullptr};
    QLabel* m_gainNote{nullptr};
    QLabel* m_validityLabel{nullptr};
    QHash<QString, QCheckBox*> m_bandCovered;
    QHash<QString, QDoubleSpinBox*> m_bandGain;
    QHash<QString, QDoubleSpinBox*> m_bandNominal;
    QCheckBox* m_measureCheck{nullptr};
    QSpinBox* m_feedbackAttSpin{nullptr};
    QDoubleSpinBox* m_portLossSpin{nullptr};
    QDoubleSpinBox* m_couplingSpin{nullptr};
    QLabel* m_measureNote{nullptr};
};

} // namespace AetherSDR
