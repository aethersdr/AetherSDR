#pragma once

#include <QPointer>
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

private:
    void refresh();
    void setLabelText(QLabel* label, const QString& text);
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
};

} // namespace AetherSDR
