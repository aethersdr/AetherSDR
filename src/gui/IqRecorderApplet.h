#pragma once

#include "CanonSurface.h"

#include <QPointer>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace AetherSDR {

class IqRecorderModel;

// Records a DAX IQ channel that is on to a file (#7707). It shows and drives
// IqRecorderModel and holds no radio state of its own.
class IqRecorderApplet : public CanonApplet {
    Q_OBJECT

public:
    explicit IqRecorderApplet(QWidget* parent = nullptr);

    void setModel(IqRecorderModel* model);

private:
    void toggleRecording();
    void chooseFolder();
    void showFolder();
    void refreshChannels();
    void refresh();
    void announce(const QString& message, bool fault);

    QPointer<IqRecorderModel> m_model;
    QComboBox* m_channel{nullptr};
    QPushButton* m_record{nullptr};
    QWidget* m_figures{nullptr};
    QLabel* m_time{nullptr};
    QLabel* m_size{nullptr};
    QLabel* m_gaps{nullptr};
    QLabel* m_status{nullptr};
    QPushButton* m_settingsButton{nullptr};
    QWidget* m_settings{nullptr};
    QLineEdit* m_folder{nullptr};
    QPushButton* m_changeFolder{nullptr};
    int m_shownState = -1;      // the last IqRecorderStatus::State announced
};

} // namespace AetherSDR
