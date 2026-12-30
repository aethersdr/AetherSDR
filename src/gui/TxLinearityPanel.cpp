#include "TxLinearityPanel.h"

#include "CanonIndicators.h"
#include "CanonScrollBarStyle.h"
#include "TxLinearityLiveView.h"
#include "TxLinearitySpectrumView.h"
#include "ComboStyle.h"
#include "core/ThemeManager.h"
#include "core/TxKeyingMarker.h"
#include "models/TxLinearityModel.h"

#include <QAccessible>
#include <QCheckBox>
#include <QAbstractItemView>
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
#include <QStyledItemDelegate>
#include <QVBoxLayout>

#include <algorithm>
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

QScrollArea* scrolled(QWidget* content, QWidget* parent)
{
    auto* scroll = new QScrollArea(parent);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(content);
    return scroll;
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
    applyCanonSheet(this, [] { return QStringLiteral(
        "QPushButton, QComboBox { color: {{color.canon.ink}}; background: {{color.canon.nested}};"
        " border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; padding: 3px 9px; font-size: 11px; }"
        "QPushButton { font-weight: 600; }"
        "QPushButton:hover, QComboBox:hover { border-color: {{color.canon.cyan}}; }"
        "QPushButton:focus, QComboBox:focus { border: 2px solid {{color.canon.ink}}; padding: 2px 8px; }"
        "QCheckBox { color: {{color.canon.ink}}; font-size: 11px; }"
        "QCheckBox:focus { text-decoration: underline; }"
        "QPushButton:disabled, QComboBox:disabled, QCheckBox:disabled { color: {{color.canon.muted}};"
        " border-color: {{color.canon.line}}; }"
        // While the test transmits, nothing on the page is as loud as this.
        "QPushButton#txLinearityStop { color: {{color.canon.onAccent}}; background: {{color.canon.danger}};"
        " border: 2px solid {{color.canon.danger}}; border-radius: 8px; font-size: 17px; font-weight: 700; }"
        "QPushButton#txLinearityStop:hover, QPushButton#txLinearityStop:focus {"
        " border-color: {{color.canon.ink}}; }"
        "QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }")
        + canonIndicatorRules() + canonScrollBarRules(); });
    auto* box = new QVBoxLayout(this);
    box->setContentsMargins(compact ? 6 : 10, 6, compact ? 6 : 10, 6);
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
    m_pages = new QStackedWidget(this);
    m_pages->addWidget(buildLivePage(compact));
    m_pages->addWidget(buildTestPage(compact));
    box->addWidget(m_pages);
    m_compact = compact;
}

TxLinearityPanel::~TxLinearityPanel() = default;

QWidget* TxLinearityPanel::buildLivePage(bool compact)
{
    auto* page = new QWidget;
    auto* col = new QVBoxLayout(page);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(4);
    m_source = label(page, tr("What is measured"), true);
    m_status = label(page, tr("Measurement status"));
    m_status->setObjectName(QStringLiteral("txLinearityStatus"));
    m_openTest = new QPushButton(tr("Two-tone test..."), page);
    m_openTest->setObjectName(QStringLiteral("txLinearityOpenTest"));
    m_openTest->setAccessibleDescription(tr("Opens the diagnostic test. Nothing is transmitted yet."));
    auto* head = new QHBoxLayout;
    auto* words = new QVBoxLayout;
    words->setSpacing(1);
    words->addWidget(m_source);
    words->addWidget(m_status);
    head->addLayout(words, 1);
    if (!compact) {
        head->addWidget(m_openTest, 0, Qt::AlignTop);
    }
    col->addLayout(head);
    m_liveView = new TxLinearityLiveView(page);
    col->addWidget(m_liveView, 2);

    // The picture's numbers in full. A page has room for two columns, with
    // each name over its value.
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(compact ? 6 : 16);
    grid->setVerticalSpacing(compact ? 2 : 0);
    int count = 0;
    const auto row = [&](const QString& name, const QString& objectName) {
        auto* title = label(page, name);
        title->setText(name);
        title->setWordWrap(false);
        ThemeManager::instance().applyStyleSheet(title, QStringLiteral(
            "QLabel { color: {{color.canon.muted}}; font-size: 10px; }"));
        auto* value = label(page, name);
        value->setObjectName(objectName);
        if (compact) {
            grid->addWidget(title, count, 0, Qt::AlignTop);
            grid->addWidget(value, count, 1);
        } else {
            grid->addWidget(title, 2 * (count / 2), count % 2);
            grid->addWidget(value, 2 * (count / 2) + 1, count % 2, Qt::AlignTop);
        }
        ++count;
        return value;
    };
    m_below = row(tr("Below your filter"), QStringLiteral("txLinearityBelow"));
    m_above = row(tr("Above your filter"), QStringLiteral("txLinearityAbove"));
    m_bandwidth = row(tr("Occupied bandwidth"), QStringLiteral("txLinearityBandwidth"));
    m_power = row(tr("Peak and average"), QStringLiteral("txLinearityPower"));
    m_floor = row(tr("Noise floor"), QStringLiteral("txLinearityFloor"));
    m_events = row(tr("Splatter bursts"), QStringLiteral("txLinearityEvents"));
    grid->setColumnStretch(1, 1);
    if (!compact) {
        grid->setColumnStretch(0, 1);
        for (QLabel* value : {m_below, m_above}) {
            value->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        }
        // A fixed place, so that the picture does not move as the sentences
        // change; in the smallest window it is the figures that give way.
        auto* figures = new QWidget;
        grid->setContentsMargins(0, 0, 0, 0);
        figures->setLayout(grid);
        const int place = 7 * m_below->fontMetrics().lineSpacing() + 6;
        figures->setMinimumHeight(place);
        auto* scroll = scrolled(figures, page);
        scroll->setMinimumHeight(44);
        scroll->setMaximumHeight(place);
        col->addWidget(scroll, 3);
        m_liveView->setMinimumHeight(144);
        m_liveView->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    } else {
        col->addLayout(grid);
    }

    m_feedbackText = label(page, tr("Feedback from the radio"));
    m_feedbackText->setObjectName(QStringLiteral("txLinearityFeedbackText"));
    col->addWidget(m_feedbackText);
    // Where the radio transmits, and where its sample comes back in.
    auto* antennas = compact ? static_cast<QBoxLayout*>(new QVBoxLayout)
                             : static_cast<QBoxLayout*>(new QHBoxLayout);
    const auto choice = [&](const QString& name, const QString& objectName, int stretch) {
        auto* pair = new QHBoxLayout;
        QLabel* text = label(page, name);
        text->setText(name);
        text->setWordWrap(false);
        auto* combo = new QComboBox(page);
        applyComboStyle(combo, QStringLiteral(
            "QComboBox { background: {{color.canon.nested}}; color: {{color.canon.ink}};"
            " border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; font-size: 11px;"
            " padding: 3px 2px 3px 9px; }"
            "QComboBox:hover { border-color: {{color.canon.cyan}}; }"
            "QComboBox:focus { border: 2px solid {{color.canon.ink}}; padding: 2px 1px 2px 8px; }"
            "QComboBox:disabled { color: {{color.canon.muted}}; border-color: {{color.canon.line}}; }"
            "QComboBox QAbstractItemView { background: {{color.canon.nested}}; color: {{color.canon.ink}};"
            " border: 1px solid {{color.canon.lineHi}}; padding: 0; outline: none; }"
            "QComboBox QAbstractItemView::item { min-height: 22px; padding: 0 8px; }"
            "QComboBox QAbstractItemView::item:selected { background: {{color.canon.cyan}};"
            " color: {{color.canon.onAccent}}; }"));
        // The open list: lines that follow the style sheet, and a frame that is
        // not left white.
        combo->setItemDelegate(new QStyledItemDelegate(combo));
        ThemeManager::instance().applyStyleSheet(combo->view()->parentWidget(), QStringLiteral(
            "background: {{color.canon.nested}}; border: none;"));
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(6);
        combo->setObjectName(objectName);
        combo->setAccessibleName(name);
        text->setBuddy(combo);
        pair->addWidget(text);
        pair->addWidget(combo, 1);
        antennas->addLayout(pair, stretch);
        return combo;
    };
    m_outputChoice = choice(tr("TX output"), QStringLiteral("txLinearityOutputChoice"), 2);
    m_feedbackChoice = choice(tr("Sampler input"), QStringLiteral("txLinearityFeedbackChoice"), 3);
    if (compact) {
        antennas->addWidget(m_openTest);
    }
    col->addLayout(antennas);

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
    connect(m_openTest, &QPushButton::clicked, this, [this] { m_pages->setCurrentIndex(1); });
    return page;
}

QWidget* TxLinearityPanel::buildTestPage(bool compact)
{
    auto* page = new QWidget;
    auto* col = new QVBoxLayout(page);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(6);
    // First what can be done, in reach without scrolling; then the picture;
    // then the words.
    auto* top = compact ? static_cast<QBoxLayout*>(new QVBoxLayout)
                        : static_cast<QBoxLayout*>(new QHBoxLayout);
    auto* back = new QPushButton(tr("Back to live"), page);
    back->setObjectName(QStringLiteral("txLinearityBack"));
    m_loadConfirmed = new QCheckBox(compact ? tr("Dummy load or clear frequency")
                                            : tr("A dummy load is connected, or this frequency is clear"),
                                    page);
    m_loadConfirmed->setObjectName(QStringLiteral("txLinearityLoadConfirmed"));
    m_loadConfirmed->setToolTip(tr("Needed again before every test."));
    m_run = new QPushButton(tr("Transmit test"), page);
    m_run->setObjectName(QStringLiteral("txLinearityRun"));
    markTxKeying(m_run);
    if (compact) {
        auto* buttons = new QHBoxLayout;
        buttons->addWidget(back);
        buttons->addWidget(m_run, 1);
        top->addWidget(m_loadConfirmed);
        top->addLayout(buttons);
    } else {
        // What is confirmed is read whole, in every size: a row of its own.
        top->addWidget(back);
        top->addStretch(1);
        top->addWidget(m_run);
        col->addWidget(m_loadConfirmed);
    }
    col->insertLayout(compact ? -1 : 0, top);
    m_testState = label(page, tr("Test status"));
    m_testState->setObjectName(QStringLiteral("txLinearityTestState"));
    col->addWidget(m_testState);

    m_testView = new TxLinearitySpectrumView(page);
    col->addWidget(m_testView, 3);
    m_verdict = label(page, tr("Verdict"), true);
    m_verdict->setObjectName(QStringLiteral("txLinearityVerdict"));
    col->addWidget(m_verdict);

    auto* words = compact ? page : new QWidget;
    auto* text = compact ? col : new QVBoxLayout(words);
    if (!compact) {
        text->setContentsMargins(0, 0, 0, 0);
        auto* scroll = scrolled(words, page);
        scroll->setMinimumHeight(56);
        col->addWidget(scroll, 2);
    }
    m_correction = new QCheckBox(tr("Radio's predistortion (SmartSignal)"), words);
    m_correction->setObjectName(QStringLiteral("txLinearityCorrection"));
    m_comparison = label(words, tr("Predistortion off and on"));
    m_comparison->setObjectName(QStringLiteral("txLinearityComparison"));
    m_products = label(words, tr("Distortion products"));
    m_products->setObjectName(QStringLiteral("txLinearityProducts"));
    m_products->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_about = label(words, tr("About this test"));
    m_about->setText(tr("This transmits. The radio makes the two tones itself, so they do not pass through "
                        "AetherTX: the test checks the radio and any amplifier, not the compressor, "
                        "AetherVoice or your audio. Stop, Back to live, closing this view and the "
                        "TUNE button all end it. The app keeps the time limit itself: if the app "
                        "hangs, only the radio's own transmit time-out or switching the radio off "
                        "ends the transmission."));
    text->addWidget(m_about);
    text->addWidget(m_correction);
    text->addWidget(m_comparison);
    text->addWidget(m_products);
    m_words = text;
    text->addStretch(1);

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
    const bool renewed = m_liveView->setSnapshot(s);
    if (int(s.state) == m_shownState && !renewed) {
        return;
    }
    const bool stateChanged = int(s.state) != m_shownState;
    m_shownState = int(s.state);
    updateFigures();
    if (stateChanged) {
        QAccessibleEvent event(m_status, QAccessible::DescriptionChanged);
        QAccessible::updateAccessibility(&event);
    }
}

void TxLinearityPanel::updateFigures()
{
    // The same moment as the numbers on top of the picture.
    const txlin::LiveSnapshot& s = m_liveView->said();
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
    if (!s.figuresValid) {
        setSpoken(m_events, none);
    } else if (s.events.empty()) {
        setSpoken(m_events, tr("none in the last 10 s"));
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
    fill(m_feedbackChoice, QStringList{tr("None (audio only)")} + inputs, QStringList{QString()} + inputs,
         m_model->feedbackInput());
    const bool running = m_model->diagnostic().state == TxLinearityModel::TestState::Running;
    const bool supported = f.state != State::Unsupported && m_feedbackChoice->count() > 1;
    const QString why = running ? tr("A test is running.")
        : f.state == State::Unsupported ? f.text : tr("Open a panadapter first.");
    setUsable(m_feedbackChoice, supported && !running, why);
    const bool onAir = m_model->transmitting();
    setUsable(m_outputChoice, !outputs.isEmpty() && !running && !onAir,
              running || onAir ? tr("Stop transmitting first.") : tr("Choose a transmit slice first."));
}

// The key that started the test stops it, and in a scrolled column the button
// comes into sight.
void TxLinearityPanel::showStop()
{
    if (m_run->hasFocus()) {
        m_stop->setFocus();
    }
    layout()->activate();
    for (QWidget* w = parentWidget(); w; w = w->parentWidget()) {
        if (auto* scroll = qobject_cast<QScrollArea*>(w)) {
            scroll->ensureWidgetVisible(m_stop);
            break;
        }
    }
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
    const bool started = running && !m_stop->isEnabled();
    setUsable(m_stop, running, tr("No test is running."));
    m_stop->setVisible(running);
    if (started) {
        showStop();
    }
    setUsable(m_run, d.state == State::Ready, status);
    // Until there is something to draw, the words have its place, what the test
    // does first.
    m_testView->setVisible(running || d.latest.has_value());
    if (d.latest.has_value() != (m_words->indexOf(m_about) > m_words->indexOf(m_products))) {
        m_words->removeWidget(m_about);
        m_words->insertWidget(d.latest ? m_words->indexOf(m_products) + 1 : 0, m_about);
    }
    m_testView->setRun({running, d.remainingMs, d.limitMs, d.averages, d.targetAverages});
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
