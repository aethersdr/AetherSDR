#pragma once

#include <QElapsedTimer>
#include <QPointer>
#include <QWidget>

#include <array>

class QComboBox;
class QLabel;
class QPushButton;
class QStackedWidget;
class QTimer;

namespace AetherSDR {

class AetherPDModel;
class TxLinearityLiveView;
class TxLinearityModel;
class TxLinearityReportDialog;
class TxLinearitySpectrumView;
class TxPowerBar;

// The linearity check: the TX Linearity window and the applet each hold one,
// over the same TxLinearityModel. The applet has only the live picture and the
// power meter: the members marked "page only" are null there. The live picture is what opens; the
// two-tone button transmits at one press and shows its own. Run A and Run B record what
// is transmitted, for the report to compare; they never transmit. Everything else there is to
// read is in the report. Telling the model whether it is visible is what starts
// and stops the measurement.
class TxLinearityPanel : public QWidget
{
    Q_OBJECT
public:
    enum class Layout { Page, Applet };
    explicit TxLinearityPanel(Layout layout, QWidget* parent = nullptr);
    ~TxLinearityPanel() override;

    void setModel(TxLinearityModel* model);
    void setPredistortion(AetherPDModel* model);   // page only

protected:
    bool event(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QWidget* buildHead();
    QWidget* buildFoot();
    QWidget* buildPredistortion();
    void updatePredistortion();
    void updateLive();
    void updateStatus();
    void updateFeedback();
    void updateTest();
    void updatePower();
    void updateReport();
    void updateRuns();
    void updateResults();
    void openReport();
    void startTest();
    void showPage(int page);
    void reportVisible(bool visible);

    QPointer<TxLinearityModel> m_model;
    QPointer<AetherPDModel> m_pd;
    int m_shownState{-1};
    bool m_compact{false};
    QString m_notice;   // why the test did not start, for a few seconds

    QStackedWidget* m_pages{nullptr};
    TxLinearityLiveView* m_liveView{nullptr};
    TxPowerBar* m_powerBar{nullptr};
    // Page only.
    QLabel* m_status{nullptr};
    QPushButton* m_stop{nullptr};
    QPushButton* m_back{nullptr};
    std::array<QPushButton*, 2> m_runs{};   // Run A, Run B
    QPushButton* m_correction{nullptr};
    QWidget* m_pdRow{nullptr};
    QPushButton* m_pdOn{nullptr};
    QPushButton* m_pdBypass{nullptr};
    QPushButton* m_pdRelearn{nullptr};
    QPushButton* m_pdCopy{nullptr};
    QLabel* m_pdText{nullptr};
    QPushButton* m_run{nullptr};
    QPushButton* m_report{nullptr};
    QPushButton* m_clear{nullptr};
    TxLinearitySpectrumView* m_testView{nullptr};
    QComboBox* m_powerChoice{nullptr};
    QComboBox* m_outputChoice{nullptr};
    QComboBox* m_feedbackChoice{nullptr};
    QTimer* m_powerTimer{nullptr};
    QElapsedTimer m_clockAge;
    QTimer* m_reportTimer{nullptr};
    QTimer* m_noticeTimer{nullptr};
    QPointer<TxLinearityReportDialog> m_reportDialog;
};

} // namespace AetherSDR
