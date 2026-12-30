#include "TxLinearityPanel.h"

#include "TxLinearityLiveView.h"
#include "TxLinearitySpectrumView.h"
#include "core/ThemeManager.h"
#include "core/TxKeyingMarker.h"
#include "models/TxLinearityModel.h"

#include <QAccessible>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr qint64 kFigureIntervalMs = 250;   // numbers a person can read

QLabel* label(QWidget* parent, const QString& name, bool strong = false)
{
    auto* out = new QLabel(parent);
    out->setWordWrap(true);
    out->setAccessibleName(name);
    ThemeManager::instance().applyStyleSheet(out, strong
        ? QStringLiteral("QLabel { color: {{color.text.primary}}; font-size: 13px; font-weight: bold; }")
        : QStringLiteral("QLabel { color: {{color.text.secondary}}; font-size: 11px; }"));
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
void setUsable(QWidget* w, bool on, const QString& reason)
{
    w->setEnabled(on);
    w->setToolTip(on ? QString() : reason);
    w->setAccessibleDescription(on ? QString() : reason);
}

QString db(double value)
{
    const QString text = QString::number(value, 'f', 1);
    return text == QLatin1String("-0.0") ? QStringLiteral("0.0") : text;
}

QString sideText(const txlin::SpillSide& side)
{
    if (!side.valid) {
        return QObject::tr("no room to measure");
    }
    QString text = side.limitedByFloor
        ? QObject::tr("nothing above the noise (below %1 dB)").arg(db(side.shoulderDb))
        : QObject::tr("%1 dB at %2 Hz").arg(db(side.shoulderDb)).arg(qRound(side.shoulderHz));
    if (side.adjacentValid) {
        text += QObject::tr(", next channel %1 dB").arg(db(side.adjacentDb));
    }
    if (side.otherSignals) {
        text += QObject::tr(" (another signal there was left out)");
    }
    return text;
}

} // namespace

TxLinearityPanel::TxLinearityPanel(Layout layout, QWidget* parent) : QWidget(parent)
{
    const bool compact = layout == Layout::Applet;
    setObjectName(compact ? QStringLiteral("txLinearityApplet") : QStringLiteral("txLinearityPage"));
    setAccessibleName(tr("Transmit linearity"));
    ThemeManager::instance().applyStyleSheet(this, QStringLiteral(
        "QPushButton, QComboBox { color: {{color.text.primary}}; background: {{color.background.1}};"
        " border: 1px solid {{color.border.strong}}; border-radius: 3px; padding: 4px 10px; font-size: 11px; }"
        "QPushButton:hover { background: {{color.background.2}}; }"
        "QPushButton:focus, QComboBox:focus { border-color: {{color.accent}}; }"
        "QCheckBox { color: {{color.text.primary}}; font-size: 11px; }"
        "QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid {{color.text.secondary}};"
        " border-radius: 3px; background: {{color.background.1}}; }"
        "QCheckBox::indicator:checked { background: {{color.accent}}; }"
        "QCheckBox:focus { text-decoration: underline; }"
        "QPushButton:disabled, QComboBox:disabled, QCheckBox:disabled { color: {{color.text.disabled}}; }"
        "QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }"));
    auto* box = new QVBoxLayout(this);
    box->setContentsMargins(compact ? 6 : 10, 6, compact ? 6 : 10, 6);
    m_pages = new QStackedWidget(this);
    m_pages->addWidget(buildLivePage(compact));
    QWidget* test = buildTestPage(compact);
    if (!compact) {
        auto* scroll = new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(test);
        test = scroll;
    }
    m_pages->addWidget(test);
    box->addWidget(m_pages);
    m_compact = compact;
}

TxLinearityPanel::~TxLinearityPanel() = default;

QWidget* TxLinearityPanel::buildLivePage(bool compact)
{
    auto* page = new QWidget;
    auto* col = new QVBoxLayout(page);
    col->setContentsMargins(0, 0, 0, 0);
    m_source = label(page, tr("What is measured"), true);
    m_status = label(page, tr("Measurement status"));
    m_status->setObjectName(QStringLiteral("txLinearityStatus"));
    col->addWidget(m_source);
    col->addWidget(m_status);
    m_liveView = new TxLinearityLiveView(page);
    col->addWidget(m_liveView, 1);

    auto* grid = new QGridLayout;
    grid->setColumnStretch(1, 1);
    const auto row = [&](const QString& name, const QString& objectName) {
        const int at = grid->rowCount();
        auto* title = label(page, name);
        title->setText(name);
        title->setWordWrap(false);
        auto* value = label(page, name);
        value->setObjectName(objectName);
        grid->addWidget(title, at, 0, Qt::AlignTop);
        grid->addWidget(value, at, 1);
        return value;
    };
    m_bandwidth = row(tr("Occupied bandwidth"), QStringLiteral("txLinearityBandwidth"));
    m_below = row(tr("Below your filter"), QStringLiteral("txLinearityBelow"));
    m_above = row(tr("Above your filter"), QStringLiteral("txLinearityAbove"));
    m_power = row(tr("Peak and average"), QStringLiteral("txLinearityPower"));
    m_floor = row(tr("Noise floor"), QStringLiteral("txLinearityFloor"));
    m_events = row(tr("Splatter bursts"), QStringLiteral("txLinearityEvents"));
    col->addLayout(grid);

    m_feedbackText = label(page, tr("Feedback from the radio"));
    m_feedbackText->setObjectName(QStringLiteral("txLinearityFeedbackText"));
    col->addWidget(m_feedbackText);
    auto* feedback = compact ? static_cast<QBoxLayout*>(new QVBoxLayout)
                             : static_cast<QBoxLayout*>(new QHBoxLayout);
    m_feedbackChoice = new QComboBox(page);
    m_feedbackChoice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_feedbackChoice->setObjectName(QStringLiteral("txLinearityFeedbackChoice"));
    m_feedbackChoice->setAccessibleName(tr("Panadapter that hears the radio's output"));
    m_feedbackButton = new QPushButton(tr("Use as feedback"), page);
    m_feedbackButton->setObjectName(QStringLiteral("txLinearityFeedbackButton"));
    m_openTest = new QPushButton(tr("Two-tone test..."), page);
    m_openTest->setObjectName(QStringLiteral("txLinearityOpenTest"));
    m_openTest->setAccessibleDescription(tr("Opens the diagnostic test. Nothing is transmitted yet."));
    feedback->addWidget(m_feedbackChoice, 1);
    feedback->addWidget(m_feedbackButton);
    feedback->addWidget(m_openTest);
    col->addLayout(feedback);

    connect(m_feedbackButton, &QPushButton::clicked, this, [this] {
        if (!m_model) {
            return;
        }
        const auto state = m_model->feedback().state;
        if (state == TxLinearityModel::FeedbackState::Connected
            || state == TxLinearityModel::FeedbackState::Connecting) {
            m_model->disconnectFeedback();
        } else {
            m_model->connectFeedback(m_feedbackChoice->currentData().toString());
        }
    });
    connect(m_openTest, &QPushButton::clicked, this, [this] { m_pages->setCurrentIndex(1); });
    return page;
}

QWidget* TxLinearityPanel::buildTestPage(bool compact)
{
    auto* page = new QWidget;
    auto* col = new QVBoxLayout(page);
    col->setContentsMargins(0, 0, 0, 0);
    auto* top = new QHBoxLayout;
    auto* back = new QPushButton(tr("Back to live"), page);
    back->setObjectName(QStringLiteral("txLinearityBack"));
    top->addWidget(back);
    top->addStretch(1);
    col->addLayout(top);

    auto* about = label(page, tr("About this test"));
    about->setText(tr("This transmits. The radio makes the two tones itself, so they do not pass through "
                      "AetherTX: the test checks the radio and any amplifier, not the compressor, "
                      "AetherVoice or your audio. Stop, Back to live, closing this view and the "
                      "TUNE button all end it. The app keeps the time limit itself: if the app "
                      "hangs, only the radio's own transmit time-out or switching the radio off "
                      "ends the transmission."));
    col->addWidget(about);
    m_loadConfirmed = new QCheckBox(compact ? tr("Dummy load or clear frequency")
                                            : tr("A dummy load is connected, or this frequency is clear"),
                                    page);
    m_loadConfirmed->setObjectName(QStringLiteral("txLinearityLoadConfirmed"));
    m_loadConfirmed->setToolTip(tr("Needed again before every test."));
    col->addWidget(m_loadConfirmed);

    auto* buttons = new QHBoxLayout;
    m_run = new QPushButton(tr("Transmit test"), page);
    m_run->setObjectName(QStringLiteral("txLinearityRun"));
    markTxKeying(m_run);
    m_stop = new QPushButton(tr("Stop"), page);
    m_stop->setObjectName(QStringLiteral("txLinearityStop"));
    buttons->addWidget(m_run);
    buttons->addWidget(m_stop);
    buttons->addStretch(1);
    col->addLayout(buttons);
    m_testState = label(page, tr("Test status"));
    m_testState->setObjectName(QStringLiteral("txLinearityTestState"));
    col->addWidget(m_testState);

    m_testView = new TxLinearitySpectrumView(page);
    m_testView->setMinimumSize(180, compact ? 130 : 170);
    col->addWidget(m_testView, 1);
    m_verdict = label(page, tr("Verdict"), true);
    m_verdict->setObjectName(QStringLiteral("txLinearityVerdict"));
    m_products = label(page, tr("Distortion products"));
    m_products->setObjectName(QStringLiteral("txLinearityProducts"));
    m_products->setTextInteractionFlags(Qt::TextSelectableByMouse);
    col->addWidget(m_verdict);
    col->addWidget(m_products);

    m_correction = new QCheckBox(tr("Radio's predistortion (SmartSignal)"), page);
    m_correction->setObjectName(QStringLiteral("txLinearityCorrection"));
    m_comparison = label(page, tr("Predistortion off and on"));
    m_comparison->setObjectName(QStringLiteral("txLinearityComparison"));
    col->addWidget(m_correction);
    col->addWidget(m_comparison);

    connect(back, &QPushButton::clicked, this, [this] {
        if (m_model) {
            m_model->stopTwoToneTest();   // Stop is on the page that goes away
        }
        m_pages->setCurrentIndex(0);
    });
    connect(m_loadConfirmed, &QCheckBox::clicked, this, [this](bool on) {
        if (m_model) {
            m_model->setLoadConfirmed(on);
        }
    });
    connect(m_run, &QPushButton::clicked, this, [this] {
        if (m_model) {
            (void)m_model->startTwoToneTest(this);
        }
    });
    connect(m_stop, &QPushButton::clicked, this, [this] {
        if (m_model) {
            m_model->stopTwoToneTest();
        }
    });
    connect(m_correction, &QCheckBox::clicked, this, [this](bool on) {
        if (m_model && !m_model->setCorrectionEnabled(on)) {
            updateTest();
        }
    });
    return page;
}

void TxLinearityPanel::setModel(TxLinearityModel* model)
{
    if (m_model == model) {
        return;
    }
    reportVisible(false);
    if (m_model) {
        disconnect(m_model, nullptr, this, nullptr);
    }
    m_model = model;
    if (!m_model) {
        return;
    }
    connect(m_model, &TxLinearityModel::liveChanged, this, &TxLinearityPanel::updateLive);
    connect(m_model, &TxLinearityModel::feedbackChanged, this, &TxLinearityPanel::updateFeedback);
    connect(m_model, &TxLinearityModel::diagnosticChanged, this, &TxLinearityPanel::updateTest);
    reportVisible(isVisible());
    updateLive();
    updateFeedback();
    updateTest();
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
}

// The applet column gives a widget its minimum height, and wrapped text needs
// one that follows the width.
bool TxLinearityPanel::event(QEvent* event)
{
    const bool handled = QWidget::event(event);
    if (m_compact && (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest)) {
        const int wanted = layout()->heightForWidth(width());
        if (wanted > 0 && wanted != minimumHeight()) {
            setMinimumHeight(wanted);
        }
    }
    return handled;
}

void TxLinearityPanel::hideEvent(QHideEvent* event)
{
    reportVisible(false);
    QWidget::hideEvent(event);
}

void TxLinearityPanel::updateLive()
{
    if (!m_model || !isVisible()) {
        return;
    }
    const txlin::LiveSnapshot& s = m_model->live();
    m_liveView->setSnapshot(s);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (int(s.state) == m_shownState && now - m_figuresAtMs < kFigureIntervalMs) {
        return;
    }
    const bool stateChanged = int(s.state) != m_shownState;
    m_shownState = int(s.state);
    m_figuresAtMs = now;
    updateFigures();
    if (stateChanged) {
        QAccessibleEvent event(m_status, QAccessible::DescriptionChanged);
        QAccessible::updateAccessibility(&event);
    }
}

void TxLinearityPanel::updateFigures()
{
    const txlin::LiveSnapshot& s = m_model->live();
    setSpoken(m_source,
              s.source == txlin::LiveSource::RadioOutput ? tr("Radio's output")
                  : s.source == txlin::LiveSource::AetherTxOutput
                  ? tr("AetherTX's output: says nothing about your transmitter or amplifier")
                  : tr("Nothing is measured"));

    QString status;
    if (s.state == txlin::LiveState::Collecting && s.speechSeconds > 0.0) {
        status = tr("Collecting speech: %1 of %2 s")
                     .arg(db(std::min(s.speechSeconds, s.neededSeconds)), db(s.neededSeconds));
    } else if (s.state == txlin::LiveState::Valid) {
        status = tr("Measuring your signal now");
    } else if (s.state == txlin::LiveState::Held) {
        status = tr("Your last transmission, at %1")
                     .arg(QLocale().toString(QDateTime::fromMSecsSinceEpoch(s.measuredAtMs).time(),
                                             QLocale::ShortFormat));
    }
    if (!s.reason.empty() && !(s.state == txlin::LiveState::Collecting && !status.isEmpty())) {
        status += (status.isEmpty() ? QString() : QStringLiteral(". ")) + QString::fromStdString(s.reason);
    }
    if (s.clipping) {
        status += tr(". The audio is clipping");
    }
    setSpoken(m_status, status);

    const QString none = QStringLiteral("--");
    if (!s.figuresValid) {
        for (QLabel* value : {m_bandwidth, m_below, m_above, m_power, m_floor}) {
            setSpoken(value, none);
        }
    } else {
        QString bandwidth = tr("%1 Hz hold 99 % of the power").arg(qRound(s.occupiedHz()));
        if (s.mode == txlin::LiveMode::Am) {
            bandwidth += tr(" (the carrier counts, so AM reads narrow)");
        }
        setSpoken(m_bandwidth, bandwidth);
        setSpoken(m_below, sideText(s.lower));
        setSpoken(m_above, sideText(s.upper));
        setSpoken(m_power, s.powerValid
            ? tr("peak %1 dB over average").arg(db(s.peakToAverageDb))
            : tr("not shown for this mode"));
        setSpoken(m_floor, tr("%1 dB: weaker spill cannot be seen").arg(db(s.noiseFloorDb)));
    }
    if (s.events.empty()) {
        setSpoken(m_events, s.figuresValid ? tr("none in the last 10 s") : none);
    } else {
        const txlin::SplatterEvent& e = s.events.back();
        setSpoken(m_events, tr("%1 in the last 10 s, newest %2 dB %3 your filter")
                                .arg(s.events.size())
                                .arg(db(e.levelDb), e.upper ? tr("above") : tr("below")));
    }
}

void TxLinearityPanel::updateFeedback()
{
    if (!m_model || !isVisible()) {
        return;
    }
    using State = TxLinearityModel::FeedbackState;
    const TxLinearityModel::Feedback& f = m_model->feedback();
    setSpoken(m_feedbackText, f.text, /*announce=*/true);
    const bool inUse = f.state == State::Connected || f.state == State::Connecting;
    {
        const QSignalBlocker block(m_feedbackChoice);
        const QString current = m_feedbackChoice->currentData().toString();
        m_feedbackChoice->clear();
        for (const TxLinearityModel::FeedbackChoice& c : m_model->feedbackChoices()) {
            m_feedbackChoice->addItem(c.transmitAntenna ? tr("%1 (transmit antenna)").arg(c.label)
                                                        : c.label, c.panId);
        }
        m_feedbackChoice->setCurrentIndex(std::max(0, m_feedbackChoice->findData(current)));
    }
    const bool running = m_model->diagnostic().state == TxLinearityModel::TestState::Running;
    const bool supported = f.state != State::Unsupported && m_feedbackChoice->count() > 0;
    const QString why = running ? tr("A test is running.")
        : f.state == State::Unsupported ? f.text : tr("Open a panadapter first.");
    setUsable(m_feedbackChoice, supported && !inUse && !running, inUse ? tr("Stop using this feedback first.") : why);
    m_feedbackButton->setText(inUse ? tr("Stop feedback") : tr("Use as feedback"));
    setUsable(m_feedbackButton, supported && !running, why);
}

void TxLinearityPanel::updateTest()
{
    if (!m_model || !isVisible()) {
        return;
    }
    using State = TxLinearityModel::TestState;
    const TxLinearityModel::Diagnostic& d = m_model->diagnostic();
    const bool running = d.state == State::Running;
    {
        const QSignalBlocker block(m_loadConfirmed);
        m_loadConfirmed->setChecked(m_model->loadConfirmed());
    }

    QString status;
    if (running) {
        status = tr("Transmitting: %1 of %2 averages, stops in %3 s at the latest")
                     .arg(d.averages).arg(std::max(1, d.targetAverages))
                     .arg(double(d.remainingMs) / 1000.0, 0, 'f', 1);
    } else {
        status = d.reason;
        if (d.state == State::CoolingDown) {
            status += (status.isEmpty() ? QString() : QStringLiteral(". "))
                + tr("The next test can start in %1 s").arg((d.cooldownMs + 999) / 1000);
        } else if (d.state != State::Unavailable) {
            QStringList missing;
            for (const TxLinearityModel::SetupStep& step : d.steps) {
                if (!step.done) {
                    missing << step.text;
                }
            }
            if (!missing.isEmpty()) {
                status += (status.isEmpty() ? QString() : QStringLiteral(". "))
                    + tr("Still to do: %1").arg(missing.join(QStringLiteral("; ")));
            } else if (status.isEmpty()) {
                status = tr("Ready. Transmits at the radio's Tune power (%1) for up to %2 s")
                             .arg(d.tunePower).arg(d.limitMs / 1000);
            }
        }
        for (const QString& warning : d.warnings) {
            status += QStringLiteral(". ") + warning;
        }
    }
    setSpoken(m_testState, status, /*announce=*/!running && d.state != State::CoolingDown);
    setUsable(m_run, d.state == State::Ready, status);
    setUsable(m_stop, running, tr("No test is running."));
    setUsable(m_loadConfirmed, !running && d.state != State::Unavailable, status);

    if (!d.latest) {
        m_testView->clear();
        m_testView->clearReferenceResult();
        setSpoken(m_verdict, tr("No test yet"));
        setSpoken(m_products, QString());
    } else {
        const txlin::LinearityResult& r = d.latest->measurement;
        m_testView->setResult(r);
        if (d.correctionOff && d.latest->correction.enabled) {
            m_testView->setReferenceResult(d.correctionOff->measurement);
        } else {
            m_testView->clearReferenceResult();
        }
        setSpoken(m_verdict, QString::fromStdString(d.latest->limits.text), /*announce=*/true);
        QStringList lines;
        for (const txlin::ImdProduct& p : r.products) {
            const QString name = tr("IMD%1 %2").arg(p.order).arg(p.upper ? tr("upper") : tr("lower"));
            lines << (p.limitedByNoiseFloor
                ? tr("%1: below the noise floor").arg(name)
                : tr("%1: %2 dB from one tone, %3 dB from PEP (limit %4)")
                      .arg(name, db(p.dbcPerTone), db(p.dbcPep),
                           db(txlin::csiLimitDbcPerTone(p.order))));
        }
        const auto band = [&](const QString& name, const std::optional<txlin::BandPower>& low,
                              const std::optional<txlin::BandPower>& high) {
            if (low && high) {
                const auto one = [](const txlin::BandPower& b) {
                    return (b.limitedByNoiseFloor ? tr("below %1") : QStringLiteral("%1"))
                        .arg(db(b.dbcPerTone));
                };
                lines << tr("%1: %2 and %3 dB from one tone, below and above")
                             .arg(name, one(*low), one(*high));
            }
        };
        if (r.valid) {
            band(tr("Shoulder"), r.shoulderLow, r.shoulderHigh);
            band(tr("Adjacent channel"), r.acprLow, r.acprHigh);
            lines << tr("Noise floor: %1 dB from one tone")
                         .arg(db(r.noiseFloorDb - 0.5 * (r.tone1.powerDb + r.tone2.powerDb)));
            lines << (r.envelope.valid
                ? tr("Gain at the peaks: %1 dB, phase shift %2 degrees (for these two tones only)")
                      .arg(db(r.envelope.compressionDb), db(r.envelope.phaseShiftDeg))
                : tr("Gain and phase curve: %1").arg(QString::fromStdString(r.envelope.invalidReason)));
            lines << tr("Limits: %1. One measurement, not a certification.")
                         .arg(QString::fromLatin1(txlin::csiSource()));
        }
        setSpoken(m_products, lines.join(QLatin1Char('\n')));
    }

    {
        const QSignalBlocker block(m_correction);
        m_correction->setChecked(d.correction.enabled);
    }
    setUsable(m_correction, d.correction.available && !running,
              running ? tr("A test is running.") : d.correction.text);
    QString comparison = d.correction.text;
    if (d.correction.available) {
        if (d.comparison.valid) {
            const auto one = [](int order, const std::optional<double>& v) {
                return v ? tr("IMD%1 %2%3 dB").arg(order).arg(*v > 0.0 ? QStringLiteral("+") : QString(), db(*v))
                         : tr("IMD%1 below the noise").arg(order);
            };
            comparison += tr(". On compared with off: %1, %2, %3")
                              .arg(one(3, d.comparison.imd3Db), one(5, d.comparison.imd5Db),
                                   one(7, d.comparison.imd7Db));
        } else {
            comparison += QStringLiteral(". ") + d.comparison.reason;
        }
    }
    setSpoken(m_comparison, comparison);
}

} // namespace AetherSDR
