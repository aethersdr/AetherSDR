#pragma once

#include "CanonWindow.h"
#include "core/MqttSettings.h"

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace AetherSDR {

// The MQTT broker, subscriptions and publish buttons: a short-lived
// CanonWindow dialog (style guide, RFC #6226). OK and Apply save; Cancel,
// the corner button, Escape and Ctrl+W close without saving.
class MqttSettingsDialog : public CanonWindow {
    Q_OBJECT

public:
    explicit MqttSettingsDialog(QWidget* parent = nullptr);

signals:
    // Emitted by Save only when the password field holds the stored password
    // (its keychain read finished) or the operator edited it; otherwise Save
    // leaves the stored password alone and only settingsSaved() follows.
    void passwordSaved(const QString& password);
    void settingsSaved();

private:
    void buildUi();
    void loadSettings();
    void updatePlaintextWarning();
    void saveSettings();
    void loadPasswordFromKeychain();
    void savePasswordToKeychain(const QString& password);

    void addTopicRow(const MqttTopicDef& def = {});
    void removeSelectedTopicRows();
    QVector<MqttTopicDef> topicRows() const;

    void addButtonRow(const MqttButtonDef& def = {});
    void removeSelectedButtonRows();
    QVector<MqttButtonDef> buttonRows() const;
    void updateButtonControls();

    QLineEdit* m_hostEdit{nullptr};
    QSpinBox*  m_portSpin{nullptr};
    QLineEdit* m_userEdit{nullptr};
    QLineEdit* m_passEdit{nullptr};
    bool       m_passwordLoaded{false};
    bool       m_passwordEdited{false};
    QCheckBox* m_tlsCheck{nullptr};
    QLabel*    m_plaintextWarning{nullptr};
    QLineEdit* m_caFileEdit{nullptr};
    QTableWidget* m_topicsTable{nullptr};
    QTableWidget* m_buttonsTable{nullptr};
    QPushButton*  m_addButtonRowBtn{nullptr};

    QVector<QCheckBox*> m_internalSubBoxes;
    QVector<QCheckBox*> m_internalPubBoxes;
};

} // namespace AetherSDR
