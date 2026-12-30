#pragma once

#include <QPointer>
#include <QWidget>

class QBoxLayout;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QStackedWidget;

namespace AetherSDR {

class TxLinearityLiveView;
class TxLinearityModel;
class TxLinearitySpectrumView;

// The linearity check: AetherTX's Linearity tab and the applet each hold one,
// over the same TxLinearityModel. The live page is what
// opens; the two-tone test is behind a button. Telling the model whether it is
// visible is what starts and stops the measurement.
class TxLinearityPanel : public QWidget
{
    Q_OBJECT
public:
    enum class Layout { Page, Applet };
    explicit TxLinearityPanel(Layout layout, QWidget* parent = nullptr);
    ~TxLinearityPanel() override;

    void setModel(TxLinearityModel* model);

protected:
    bool event(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QWidget* buildLivePage(bool compact);
    QWidget* buildTestPage(bool compact);
    void updateLive();
    void updateFigures();
    void updateFeedback();
    void updateTest();
    void showStop();
    void reportVisible(bool visible);

    QPointer<TxLinearityModel> m_model;
    int m_shownState{-1};
    bool m_compact{false};

    QStackedWidget* m_pages{nullptr};
    QLabel* m_source{nullptr};
    QLabel* m_status{nullptr};
    TxLinearityLiveView* m_liveView{nullptr};
    QLabel* m_bandwidth{nullptr};
    QLabel* m_below{nullptr};
    QLabel* m_above{nullptr};
    QLabel* m_power{nullptr};
    QLabel* m_floor{nullptr};
    QLabel* m_events{nullptr};
    QComboBox* m_outputChoice{nullptr};     // where the radio transmits
    QComboBox* m_feedbackChoice{nullptr};   // where its sample comes in
    QLabel* m_feedbackText{nullptr};
    QPushButton* m_openTest{nullptr};

    QLabel* m_testState{nullptr};
    QCheckBox* m_loadConfirmed{nullptr};
    QPushButton* m_run{nullptr};
    QPushButton* m_stop{nullptr};
    TxLinearitySpectrumView* m_testView{nullptr};
    QLabel* m_verdict{nullptr};
    QLabel* m_about{nullptr};
    QBoxLayout* m_words{nullptr};
    QLabel* m_products{nullptr};
    QCheckBox* m_correction{nullptr};
    QLabel* m_comparison{nullptr};
};

} // namespace AetherSDR
