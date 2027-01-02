#include "TxLinearityPanel.h"

#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "TxLinearityLiveView.h"
#include "TxLinearityReport.h"
#include "TxLinearitySpectrumView.h"
#include "TxPowerBar.h"
#include "LightCombo.h"
#include "core/ThemeManager.h"
#include "core/TxKeyingMarker.h"
#include "models/AetherPDModel.h"
#include "models/TxLinearityModel.h"

#include <QAccessible>
#include <QClipboard>
#include <QGuiApplication>
#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr int kStopHeight = 46;

QLabel* label(QWidget* parent, const QString& name, bool strong = false)
{
    auto* out = new QLabel(parent);
    out->setWordWrap(true);
    out->setAccessibleName(name);
    ThemeManager::instance().applyStyleSheet(out, strong
        ? QStringLiteral("QLabel { color: {{color.canon.ink}}; font-size: 13px; font-weight: 600; }")
        : QStringLiteral("QLabel { color: {{color.canon.inkSoft}}; font-size: 11px; }"));
    return out;
}

void setSpoken(QLabel* target, const QString& text, bool announce = false)
{
    if (target->text() == text) {
        return;
    }
    target->setText(text);
    target->setAccessibleDescription(text);
    if (announce) {
        QAccessibleEvent event(target, QAccessible::DescriptionChanged);
        QAccessible::updateAccessibility(&event);
    }
}

// Dimmed with the reason where a screen reader and the pointer both find it.
void setUsable(QWidget* w, bool on, const QString& reason, const QString& whenOn = {})
{
    w->setEnabled(on);
    w->setToolTip(on ? whenOn : reason);
    w->setAccessibleDescription(on ? whenOn : reason);
}


} // namespace

TxLinearityPanel::TxLinearityPanel(Layout layout, QWidget* parent) : QWidget(parent), m_compact(layout == Layout::Applet)
{
    const bool compact = m_compact;
    setObjectName(compact ? QStringLiteral("txLinearityApplet") : QStringLiteral("txLinearityPage"));
    setAccessibleName(tr("Transmit linearity"));
    applyCanonSheet(this, [] { return QStringLiteral(
        "QPushButton { color: {{color.canon.ink}}; background: {{color.canon.key|color.canon.nested}};"
        " border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; padding: 3px 9px; font-size: 11px; }"
        "QPushButton { font-weight: 600; padding: 3px 4px; }"
        "QPushButton:hover { border-color: {{color.canon.cyan}}; }"
        "QPushButton:focus { border: 2px solid {{color.canon.ink}}; }"
        "QPushButton:focus { padding: 2px 3px; }"
        "QCheckBox { color: {{color.canon.ink}}; font-size: 11px; }"
        "QCheckBox:focus { text-decoration: underline; }"
        "QPushButton:disabled, QCheckBox:disabled { color: {{color.canon.muted}};"
        " border-color: {{color.canon.line}}; }"
        "QPushButton#txLinearityCorrection:checked, QPushButton#aetherPdOn:checked,"
        " QPushButton#aetherPdBypass:checked { color: {{color.canon.onAccent}};"
        " background: {{color.canon.cyan}}; border-color: {{color.canon.cyan}}; }"
        // Recording: as on a recorder.
        "QPushButton#txLinearityRunA:checked, QPushButton#txLinearityRunB:checked {"
        " border-color: {{color.canon.danger}}; background: {{color.canon.control}}; }"
        "QPushButton#txLinearityRun:enabled { border-color: {{color.canon.danger}}; }"
        // While the test transmits, nothing on the page is as loud as this.
        "QPushButton#txLinearityStop { color: {{color.canon.onAccent}}; background: {{color.canon.danger}};"
        " border: 2px solid {{color.canon.danger}}; border-radius: 8px; font-size: 17px; font-weight: 700; }"
        "QPushButton#txLinearityStop:hover, QPushButton#txLinearityStop:focus {"
        " border-color: {{color.canon.ink}}; }"
        "QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }")
        + canonIndicatorRules() + canonScrollBarRules(); });
    auto* box = new QVBoxLayout(this);
    box->setContentsMargins(compact ? 6 : 10, 6, compact ? 6 : 10, 6);
    m_powerBar = new TxPowerBar(this);
    m_powerBar->setObjectName(QStringLiteral("txLinearityPowerBar"));
    if (!compact) {
        // Over both pages, so that it is there whichever is open.
        m_stop = new QPushButton(tr("Stop"), this);
        m_stop->setObjectName(QStringLiteral("txLinearityStop"));
        m_stop->setMinimumHeight(kStopHeight);
        m_stop->hide();
        connect(m_stop, &QPushButton::clicked, this, [this] {
            if (m_model) {
                m_model->stopTwoToneTest();
            }
        });
        box->addWidget(m_stop);
        // Empty while all is well: the picture speaks for itself.
        m_status = label(this, tr("Status"));
        m_status->setObjectName(QStringLiteral("txLinearityStatus"));
        box->addWidget(buildHead());
        box->addWidget(buildPredistortion());
    }
    m_pages = new QStackedWidget(this);
    m_liveView = new TxLinearityLiveView(m_pages);
    m_pages->addWidget(m_liveView);
    if (compact) {
        m_pages->setMinimumHeight(m_liveView->sizeHint().height());
    } else {
        m_testView = new TxLinearitySpectrumView(m_pages);
        m_pages->addWidget(m_testView);
        m_pages->setMinimumHeight(130);
        m_pages->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    }
    box->addWidget(m_pages, 1);
    if (compact) {
        m_powerBar->setFixedHeight(m_powerBar->sizeHint().height());
        box->addWidget(m_powerBar);
    } else {
        box->addWidget(buildFoot());
    }

    m_powerTimer = new QTimer(this);
    m_powerTimer->setTimerType(Qt::PreciseTimer);
    connect(m_powerTimer, &QTimer::timeout, this, &TxLinearityPanel::updatePower);
    m_reportTimer = new QTimer(this);
    m_reportTimer->setInterval(1000);
    connect(m_reportTimer, &QTimer::timeout, this, &TxLinearityPanel::updateReport);
    m_noticeTimer = new QTimer(this);
    m_noticeTimer->setSingleShot(true);
    m_noticeTimer->setInterval(8000);
    connect(m_noticeTimer, &QTimer::timeout, this, [this] {
        m_notice.clear();
        updateStatus();
    });
}

TxLinearityPanel::~TxLinearityPanel()
{
    setModel(nullptr);
}

QWidget* TxLinearityPanel::buildHead()
{
    auto* head = new QWidget(this);
    auto* col = new QVBoxLayout(head);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(3);
    const auto button = [&](const QString& text, const char* name) {
        auto* b = new QPushButton(text, head);
        b->setObjectName(QLatin1String(name));
        b->setAutoDefault(false);
        return b;
    };
    m_back = button(tr("Back to live"), "txLinearityBack");
    m_runs = {button(tr("Run A"), "txLinearityRunA"), button(tr("Run B"), "txLinearityRunB")};
    m_correction = button(tr("APD off"), "txLinearityCorrection");
    m_correction->setCheckable(true);
    m_correction->setAccessibleName(tr("Radio's predistortion (APD)"));
    m_run = button(tr("Two-tone test"), "txLinearityRun");
    m_run->setAccessibleName(tr("Transmit the two-tone test"));
    markTxKeying(m_run);
    m_report = button(tr("Report"), "txLinearityReportButton");
    m_clear = button(tr("Clear"), "txLinearityClear");
    // Room for the longest caption, so that nothing moves as it changes.
    const auto widest = [](QPushButton* b, const QStringList& captions) {
        const QString shown = b->text();
        int width = 0;
        for (const QString& caption : captions) {
            b->setText(caption);
            width = std::max(width, b->sizeHint().width());
        }
        b->setText(shown);
        b->setMinimumWidth(width);
    };
    widest(m_correction, {tr("APD off"), tr("APD on"), tr("APD active")});
    for (QPushButton* b : m_runs) {
        b->setCheckable(true);
        widest(b, {tr("Run B"), tr("Run B \u2713"), QStringLiteral("\u25cf 0:00")});
    }
    // These four are one set, and of one size.
    const std::array results{m_runs[0], m_runs[1], m_report, m_clear};
    QSize size;
    for (QPushButton* b : results) {
        size = size.expandedTo(b->sizeHint()).expandedTo(b->minimumSize());
    }
    for (QPushButton* b : results) {
        b->setMinimumWidth(size.width());
        b->setFixedHeight(size.height());
    }

    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(4);
    for (QPushButton* b : results) {
        buttons->addWidget(b);
    }
    buttons->addStretch(1);
    buttons->addWidget(m_correction);
    buttons->addWidget(m_run);
    col->addLayout(buttons);
    auto* said = new QHBoxLayout;
    said->setSpacing(6);
    said->addWidget(m_back);
    said->addWidget(m_status, 1);
    col->addLayout(said);

    for (std::size_t i = 0; i < m_runs.size(); ++i) {
        connect(m_runs[i], &QPushButton::clicked, this, [this, i] {
            const auto slot = TxLinearityModel::RunSlot(i);
            if (m_model && m_model->recordingRun() == slot) {
                m_model->finishRun();
            } else if (m_model) {
                m_model->recordRun(slot);
            }
            updateRuns();   // the click has flipped the button
        });
    }
    connect(m_back, &QPushButton::clicked, this, [this] {
        if (m_model) {
            m_model->stopTwoToneTest();   // its picture goes away
        }
        showPage(0);
    });
    connect(m_correction, &QPushButton::clicked, this, [this](bool on) {
        if (m_model) {
            (void)m_model->setCorrectionEnabled(on);
        }
        updateTest();   // shows what the radio has, also after a refusal
    });
    connect(m_run, &QPushButton::clicked, this, &TxLinearityPanel::startTest);
    connect(m_report, &QPushButton::clicked, this, &TxLinearityPanel::openReport);
    connect(m_clear, &QPushButton::clicked, this, [this] {
        if (m_model) {
            m_model->clearResults();
        }
        showPage(0);
    });
    m_back->hide();
    return head;
}

QWidget* TxLinearityPanel::buildPredistortion()
{
    m_pdRow = new QWidget(this);
    auto* col = new QVBoxLayout(m_pdRow);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(3);
    auto* row = new QHBoxLayout;
    row->setSpacing(4);
    col->addLayout(row);
    const auto button = [&](const QString& text, const char* name) {
        auto* b = new QPushButton(text, m_pdRow);
        b->setObjectName(QLatin1String(name));
        b->setAutoDefault(false);
        row->addWidget(b);
        return b;
    };
    m_pdOn = button(tr("AetherPD"), "aetherPdOn");
    m_pdOn->setCheckable(true);
    m_pdOn->setAccessibleName(tr("AetherPD predistortion"));
    m_pdBypass = button(tr("Bypass"), "aetherPdBypass");
    m_pdBypass->setCheckable(true);
    m_pdBypass->setAccessibleName(tr("Bypass the AetherPD correction"));
    m_pdRelearn = button(tr("Calibrate"), "aetherPdRelearn");
    m_pdRelearn->setAccessibleName(tr("Calibrate AetherPD again"));
    m_pdCopy = button(tr("Copy details"), "aetherPdCopy");
    m_pdCopy->setAccessibleName(tr("Copy the AetherPD details"));
    m_pdText = label(m_pdRow, tr("AetherPD status"));
    m_pdText->setObjectName(QStringLiteral("aetherPdStatus"));
    row->addStretch(1);
    col->addWidget(m_pdText);
    connect(m_pdOn, &QPushButton::clicked, this, [this](bool on) {
        if (m_pd) { m_pd->setOn(on); }
        updatePredistortion();   // also after a refusal
    });
    connect(m_pdBypass, &QPushButton::clicked, this, [this](bool on) {
        if (m_pd) { m_pd->setBypassed(on); }
        updatePredistortion();
    });
    connect(m_pdRelearn, &QPushButton::clicked, this, [this] {
        if (m_pd) { m_pd->relearn(); }
    });
    connect(m_pdCopy, &QPushButton::clicked, this, [this] {
        if (m_pd) { QGuiApplication::clipboard()->setText(m_pd->details()); }
    });
    m_pdRow->hide();
    return m_pdRow;
}

void TxLinearityPanel::setPredistortion(AetherPDModel* model)
{
    if (m_compact || m_pd == model) {
        return;
    }
    if (m_pd) {
        disconnect(m_pd, nullptr, this, nullptr);
    }
    m_pd = model;
    if (m_pd) {
        connect(m_pd, &AetherPDModel::changed, this, &TxLinearityPanel::updatePredistortion);
    }
    updatePredistortion();
}

void TxLinearityPanel::updatePredistortion()
{
    if (m_compact) {
        return;
    }
    const bool on = m_pd && m_pd->on();
    m_pdRow->setVisible(m_pd && (on || m_pd->offered()));
    if (!m_pd) {
        return;
    }
    const QString problem = on ? QString() : m_pd->problem();
    m_pdOn->setChecked(on);
    setUsable(m_pdOn, problem.isEmpty(), problem, m_pd->about());
    m_pdBypass->setChecked(m_pd->bypassed());
    const QString off = tr("Turn AetherPD on first");
    setUsable(m_pdBypass, on, off, tr("Sends the same signal without the correction, to compare"));
    setUsable(m_pdRelearn, on, off, tr("Forgets what was learned and learns again while you transmit"));
    setUsable(m_pdCopy, on, off, tr("Copies the numbers behind this line, for a bug report"));
    const QString text = m_pd->text();
    // Spoken when the state changes, not with every new level.
    static const QRegularExpression level(QStringLiteral(" \\(.*\\)$"));
    const QString state = QString(text).remove(level);
    setSpoken(m_pdText, text, state != QString(m_pdText->text()).remove(level));
}

QWidget* TxLinearityPanel::buildFoot()
{
    auto* foot = new QWidget(this);
    auto* col = new QVBoxLayout(foot);
    col->setContentsMargins(0, 2, 0, 0);
    col->setSpacing(4);
    const auto choice = [&](QBoxLayout* into, const QString& name, const QString& objectName, int stretch) {
        // Side by side they share one row, so that equal stretch is equal width.
        QBoxLayout* const pair = stretch > 0 ? into : new QHBoxLayout;
        QLabel* text = label(foot, name);
        text->setText(name);
        text->setWordWrap(false);
        auto* combo = new LightCombo(foot);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(6);
        combo->setObjectName(objectName);
        combo->setAccessibleName(name);
        text->setBuddy(combo);
        pair->addWidget(text);
        pair->addWidget(combo, 1);
        if (pair != into) {
            into->addLayout(pair, stretch);
        }
        return combo;
    };
    auto* power = new QHBoxLayout;
    m_powerChoice = choice(power, tr("Power"), QStringLiteral("txLinearityPowerChoice"), 0);
    m_powerChoice->setAccessibleName(tr("Power measured by"));
    m_powerChoice->setMinimumContentsLength(9);   // "SPE 1.5K-FA"
    m_powerBar->setFixedHeight(m_powerChoice->sizeHint().height());
    power->addWidget(m_powerBar, 1);
    col->addLayout(power);
    // Where the radio transmits, and where its sample comes back in.
    auto* antennas = new QHBoxLayout;
    m_outputChoice = choice(antennas, tr("TX output"), QStringLiteral("txLinearityOutputChoice"), 1);
    antennas->addSpacing(14);
    m_feedbackChoice = choice(antennas, tr("Sampler input"), QStringLiteral("txLinearityFeedbackChoice"), 1);
    col->addLayout(antennas);

    connect(m_powerChoice, &QComboBox::activated, this, [this](int index) {
        if (m_model) {
            m_model->setPowerSource(m_powerChoice->itemData(index).toString());
            updatePower();
        }
    });
    connect(m_outputChoice, &QComboBox::activated, this, [this](int index) {
        if (m_model) {
            m_model->chooseTransmitOutput(m_outputChoice->itemData(index).toString());
            updateFeedback();
        }
    });
    connect(m_feedbackChoice, &QComboBox::activated, this, [this](int index) {
        if (!m_model) {
            return;
        }
        const QString input = m_feedbackChoice->itemData(index).toString();
        if (input.isEmpty()) {
            m_model->disconnectFeedback();
        } else if (input != m_model->feedbackInput()) {
            m_model->chooseFeedbackInput(input);
        }
        updateFeedback();   // the list shows what is in use, also after a refusal
    });
    return foot;
}

void TxLinearityPanel::showPage(int page)
{
    m_pages->setCurrentIndex(page);
    m_back->setVisible(page == 1);
    updateStatus();
}

void TxLinearityPanel::startTest()
{
    if (!m_model) {
        return;
    }
    m_notice.clear();
    if (m_model->startTwoToneTest(this)) {
        showPage(1);
        return;
    }
    m_notice = m_model->diagnostic().reason;
    m_noticeTimer->start();
    updateStatus();
}

void TxLinearityPanel::setModel(TxLinearityModel* model)
{
    if (m_model == model) {
        return;
    }
    if (m_model) {
        disconnect(m_model, nullptr, this, nullptr);
    }
    reportVisible(false);
    m_model = model;
    if (!m_model) {
        return;
    }
    connect(m_model, &TxLinearityModel::liveChanged, this, &TxLinearityPanel::updateLive);
    connect(m_model, &TxLinearityModel::feedbackChanged, this, &TxLinearityPanel::updateFeedback);
    connect(m_model, &TxLinearityModel::diagnosticChanged, this, &TxLinearityPanel::updateTest);
    connect(m_model, &TxLinearityModel::runsChanged, this, &TxLinearityPanel::updateRuns);
    reportVisible(isVisible());
    updateLive();
    updateFeedback();
    updateTest();
    updatePower();
}

void TxLinearityPanel::reportVisible(bool visible)
{
    if (m_model) {
        m_model->setViewVisible(this, visible);
    }
}

void TxLinearityPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    reportVisible(true);
    updateFeedback();
    updateTest();
    updatePower();
    updateRuns();
    updatePredistortion();
    // A frame of the power bar.
    const double rate = screen() ? screen()->refreshRate() : 60.0;
    m_powerTimer->start(std::clamp(int(1000.0 / std::max(rate, 1.0)), 7, 16));
}

bool TxLinearityPanel::event(QEvent* event)
{
    const bool handled = QWidget::event(event);
    if (!m_compact && event->type() == QEvent::Resize) {
        // Keep the six buttons on one row in a narrow TX Linearity window.
        m_run->setText(width() < 460 ? tr("Two-tone") : tr("Two-tone test"));
    }
    return handled;
}

void TxLinearityPanel::hideEvent(QHideEvent* event)
{
    if (!m_compact && m_model && !event->spontaneous()) {
        m_model->finishRun();   // closed, not minimized: only this window shows that a run records
    }
    reportVisible(false);
    m_powerTimer->stop();
    QWidget::hideEvent(event);
}

void TxLinearityPanel::updateLive()
{
    if (!m_model || !isVisible()) {
        return;
    }
    const txlin::LiveSnapshot& s = m_model->live();
    const bool renewed = m_liveView->setSnapshot(s);
    updateResults();
    if (int(s.state) == m_shownState && !renewed) {
        return;
    }
    m_shownState = int(s.state);
    updateStatus();
}

// A few words when something is wrong; otherwise nothing.
void TxLinearityPanel::updateStatus()
{
    if (!m_model || m_compact) {
        return;
    }
    const TxLinearityModel::Diagnostic& d = m_model->diagnostic();
    const TxLinearityModel::Feedback& f = m_model->feedback();
    const txlin::LiveSnapshot& s = m_liveView->said();
    QString text;
    if (m_pages->currentIndex() == 1) {
        text = !d.reason.isEmpty() ? d.reason
            : d.state == TxLinearityModel::TestState::Running ? d.bandEdge.join(QLatin1Char('\n'))
            : d.latest
                ? QString::fromStdString(d.latest->limits.text) : QString();
    } else if (!m_notice.isEmpty()) {
        text = m_notice;
    } else if (f.state != TxLinearityModel::FeedbackState::Connected) {
        text = f.text;
    } else if (s.state != txlin::LiveState::Idle && s.state != txlin::LiveState::Collecting
               && s.state != txlin::LiveState::NoBaseline) {
        text = QString::fromStdString(s.reason);
    }
    setSpoken(m_status, text, /*announce=*/true);
    m_status->setVisible(!text.isEmpty());
}

// "Run A", how long it has been recorded, or a check mark once there is one.
void TxLinearityPanel::updateRuns()
{
    if (!m_model || m_compact) {
        return;
    }
    for (std::size_t i = 0; i < m_runs.size(); ++i) {
        const auto slot = TxLinearityModel::RunSlot(i);
        const QString letter = i == 0 ? tr("A") : tr("B");
        const bool recording = m_model->recordingRun() == slot;
        const bool there = m_model->run(slot) != nullptr;
        const int seconds = int(m_model->recordedSeconds());
        QPushButton* b = m_runs[i];
        b->setChecked(recording);
        const QString text = recording ? QStringLiteral("\u25cf %1:%2").arg(seconds / 60)
                                             .arg(seconds % 60, 2, 10, QLatin1Char('0'))
            : there ? tr("Run %1 \u2713").arg(letter) : tr("Run %1").arg(letter);
        if (b->text() != text) {
            b->setText(text);
        }
        const QString about = recording ? tr("Recording. Transmit, then press again to finish")
            : there ? tr("Recorded. Press to record again") : tr("Records what you transmit next");
        if (b->toolTip() != about) {
            b->setAccessibleName(tr("Run %1").arg(letter));
            b->setAccessibleDescription(about);
            b->setToolTip(about);
        }
    }
    updateResults();
    if (m_reportDialog) {
        updateReport();
    }
}

// What there is to report, and to forget.
void TxLinearityPanel::updateResults()
{
    if (m_compact) {
        return;
    }
    const bool testing = m_model->diagnostic().state == TxLinearityModel::TestState::Running;
    const bool some = m_model->hasResults();
    const bool clearable = !testing && (some || m_model->recordingRun());
    if (m_report->toolTip().isEmpty() || some != m_report->isEnabled()) {
        setUsable(m_report, some, tr("Nothing measured yet"), tr("Every figure, and Run A against Run B"));
    }
    if (m_clear->toolTip().isEmpty() || clearable != m_clear->isEnabled()) {
        setUsable(m_clear, clearable, tr("Nothing to clear"), tr("Forgets both runs and every figure"));
    }
}

void TxLinearityPanel::updatePower()
{
    if (!m_model) {
        return;
    }
    // The applet's meter follows the source chosen on the page.
    const QString source = m_model->powerSource();
    const TxLinearityModel::PowerReading reading = m_model->power(source);
    m_powerBar->setReading(reading, reading.connected ? tr("No reading") : tr("No radio"));
    if (m_compact) {
        return;
    }
    // Devices come and go.
    const QList<TxLinearityModel::PowerSource> sources = m_model->powerSources();
    bool same = m_powerChoice->count() == sources.size();
    for (int i = 0; same && i < sources.size(); ++i) {
        same = m_powerChoice->itemData(i).toString() == sources[i].id && m_powerChoice->itemText(i) == sources[i].name;
    }
    if (!same) {
        m_powerChoice->clear();
        for (const TxLinearityModel::PowerSource& s : sources) {
            m_powerChoice->addItem(s.name, s.id);
        }
    }
    if (const int at = m_powerChoice->findData(source); m_powerChoice->currentIndex() != at) {
        m_powerChoice->setCurrentIndex(at);
    }
    if (m_model->recordingRun() && (!m_clockAge.isValid() || m_clockAge.elapsed() >= 100)) {
        m_clockAge.start();
        updateRuns();   // the clock
    }
}

void TxLinearityPanel::openReport()
{
    if (!m_model) {
        return;
    }
    if (!m_reportDialog) {
        m_reportDialog = new TxLinearityReportDialog(window());
        m_reportDialog->setAttribute(Qt::WA_DeleteOnClose);
    }
    updateReport();
    m_reportDialog->showAndActivate();
    m_reportTimer->start();
}

void TxLinearityPanel::updateReport()
{
    if (!m_model || !m_reportDialog) {
        m_reportTimer->stop();
        return;
    }
    m_reportDialog->setReport(txLinearityReport(*m_model, m_liveView->said()));
}

void TxLinearityPanel::updateFeedback()
{
    if (!m_model || m_compact || !isVisible()) {
        return;
    }
    using State = TxLinearityModel::FeedbackState;
    const TxLinearityModel::Feedback& f = m_model->feedback();
    updateStatus();
    // An open list keeps its lines: only a real change makes new ones.
    const auto fill = [](QComboBox* combo, const QStringList& names, const QStringList& values,
                         const QString& current) {
        const QSignalBlocker block(combo);
        bool same = names.size() == combo->count();
        for (int i = 0; same && i < names.size(); ++i) {
            same = combo->itemText(i) == names[i];
        }
        if (!same) {
            combo->clear();
            for (int i = 0; i < names.size(); ++i) {
                combo->addItem(names[i], values[i]);
            }
        }
        combo->setCurrentIndex(std::max(0, int(values.indexOf(current))));
    };
    const QStringList outputs = m_model->transmitOutputs();
    fill(m_outputChoice, outputs, outputs, m_model->transmitOutput());
    QStringList inputs;
    for (const TxLinearityModel::FeedbackChoice& c : m_model->feedbackChoices()) {
        inputs += c.antenna;
    }
    fill(m_feedbackChoice, QStringList{tr("None")} + inputs, QStringList{QString()} + inputs,
         m_model->feedbackInput());
    const bool running = m_model->diagnostic().state == TxLinearityModel::TestState::Running;
    const bool supported = f.state != State::Unsupported && m_feedbackChoice->count() > 1;
    const QString why = running ? tr("A test is running")
        : f.state == State::Unsupported ? f.text : tr("Open a panadapter first");
    const bool onAir = m_model->transmitting();
    setUsable(m_feedbackChoice, supported && !running && !onAir, onAir ? tr("Stop transmitting first") : why);
    setUsable(m_outputChoice, !outputs.isEmpty() && !running && !onAir,
              running || onAir ? tr("Stop transmitting first") : tr("Choose a transmit slice"));
}

void TxLinearityPanel::updateTest()
{
    if (!m_model || m_compact || !isVisible()) {
        return;
    }
    using State = TxLinearityModel::TestState;
    const TxLinearityModel::Diagnostic& d = m_model->diagnostic();
    const bool running = d.state == State::Running;
    const bool started = running && !m_stop->isEnabled();
    setUsable(m_stop, running, tr("No test is running"));
    m_stop->setVisible(running);
    if (started) {
        if (m_run->hasFocus()) {
            m_stop->setFocus();   // the key that started the test stops it
        }
    }
    QString about = tr("Transmits at Tune power %1 on %2. Use a dummy load.")
                        .arg(d.tunePower).arg(m_model->transmitOutput());
    for (const QString& warning : d.bandEdge + d.warnings) {
        about += QLatin1Char('\n') + warning;
    }
    setUsable(m_run, d.state == State::Ready,
              running ? tr("A test is running") : d.reason,
              about);

    m_testView->setRun({running, d.remainingMs, d.limitMs, d.averages, d.targetAverages, d.measured});
    if (d.latest) {
        m_testView->setResult(d.latest->measurement);
    } else {
        m_testView->clear();
    }
    if (d.latest && d.correctionOff && d.latest->correction.enabled) {
        m_testView->setReferenceResult(d.correctionOff->measurement);
    } else {
        m_testView->clearReferenceResult();
    }

    m_correction->setChecked(d.correction.enabled);
    m_correction->setText(!d.correction.enabled ? tr("APD off")
                          : d.correction.applied ? tr("APD active") : tr("APD on"));
    setUsable(m_correction, d.correction.available && !running,
              running ? tr("A test is running") : d.correction.text,
              tr("Predistortion: %1").arg(d.correction.text));
    updateResults();
    updateStatus();
}

} // namespace AetherSDR
