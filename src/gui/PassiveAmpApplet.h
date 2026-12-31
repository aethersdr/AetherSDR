#pragma once

#include <QPointer>
#include <QTimer>
#include <QWidget>

class QLabel;
class QPushButton;

namespace AetherSDR {

class PassiveAmpModel;

// Applet for an external amplifier with no data link: its in-line/bypass
// state, the estimated output, the gain used on the current band, and the
// warnings the estimate raises. Everything shown comes from PassiveAmpModel.
class PassiveAmpApplet : public QWidget {
    Q_OBJECT

public:
    explicit PassiveAmpApplet(QWidget* parent = nullptr);

    void setModel(PassiveAmpModel* model);

    // The output, drive and SWR labels change with every meter sample; their
    // accessible names follow at most this often, so a screen reader is not
    // flooded with NameChanged while transmitting.
    static constexpr int kLiveNameIntervalMs = 100;

private:
    void refresh();
    void setLabelText(QLabel* label, const QString& text);
    void setLiveLabelText(QLabel* label, const QString& text);
    void publishLiveNames();
    void setLabelDetail(QLabel* label, const QString& detail);
    void refreshDriveLimit();

    QPointer<PassiveAmpModel> m_model;
    QLabel* m_nameLabel{nullptr};
    QPushButton* m_inLineButton{nullptr};
    QLabel* m_outputLabel{nullptr};
    QLabel* m_gainLabel{nullptr};
    QLabel* m_driveLabel{nullptr};
    QLabel* m_limitLabel{nullptr};
    QLabel* m_swrLabel{nullptr};
    QLabel* m_warningLabel{nullptr};
    QTimer m_liveNameTimer;
};

} // namespace AetherSDR
