#include "SMeterSettingsDialog.h"

#include "AnalogMeterFaceTheme.h"
#include "CanonIndicators.h"
#include "FramelessResizer.h"
#include "GeniusSetup.h"
#include "SMeterWidget.h"

#include <QButtonGroup>
#include <QGroupBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QScrollArea>
#include <QVBoxLayout>

namespace AetherSDR {

namespace Codec = VuMeterSettingsCodec;

namespace {

// The meter is laid out at its normal applet size and drawn smaller: laid out
// at the preview's size, its labels would crowd as they never do in use.
constexpr double kPreviewScale = 0.7;
constexpr int kPreviewFrameMs = 40;
constexpr int kColumns = 5;

// Draws an off-screen meter, scaled down. The live meter announces the same
// readings, so this one's accessible name says all there is to say.
class MeterPicture : public QWidget {
public:
    explicit MeterPicture(SMeterWidget* meter)
        : m_meter(meter)
    {
        m_meter->setParent(this);
        m_meter->hide();
        m_meter->resize(m_meter->sizeHint());
        setFixedSize(m_meter->size() * kPreviewScale);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        // A hidden meter's repaint requests go nowhere, so poll it for its
        // needle movement. Runs only while this picture is on screen.
        m_frames.setInterval(kPreviewFrameMs);
        connect(&m_frames, &QTimer::timeout, this, qOverload<>(&QWidget::update));
    }

protected:
    void paintEvent(QPaintEvent*) override // a11y-check: skip -- see the class comment
    {
        QPainter painter(this);
        painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
        painter.scale(kPreviewScale, kPreviewScale);
        m_meter->render(&painter, QPoint(), QRegion(), QWidget::RenderFlags());
    }
    void showEvent(QShowEvent* event) override
    {
        QWidget::showEvent(event);
        m_frames.start();
    }
    void hideEvent(QHideEvent* event) override
    {
        m_frames.stop();
        QWidget::hideEvent(event);
    }

private:
    SMeterWidget* m_meter;
    QTimer m_frames;
};

// A radio button over its preview; a click anywhere on it chooses it.
class ChoiceCard : public QWidget {
public:
    ChoiceCard(QRadioButton* button, QWidget* preview)
        : m_button(button)
    {
        auto* column = new QVBoxLayout(this);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(4);
        column->addWidget(button);
        column->addWidget(preview);
    }

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        // Accepted, so the press does not start dragging the window.
        if (event->button() == Qt::LeftButton) {
            m_button->setFocus(Qt::MouseFocusReason);
            m_button->click();
        }
        event->accept();
    }

private:
    QRadioButton* m_button;
};

} // namespace

void SMeterSettingsDialog::applyTo(SMeterWidget* meter, const Settings& settings)
{
    meter->setFaceTheme(analogMeterFaceThemeFromId(
        Codec::normalizeFaceTheme(settings.faceTheme), AnalogMeterFaceTheme::AetherDefault));
    meter->setMultiScale(settings.multiScale, settings.allNeedles);
    meter->setTxMode(Codec::txMeterItems().value(settings.txSelect));
    meter->setRxMode(Codec::rxMeterItems().value(settings.rxSelect));
    meter->setPeakHoldEnabled(settings.peakHoldEnabled);
    meter->setPeakDecayRate(settings.peakDecayRate);
    if (settings.peakDecayRate == QLatin1String("Fast")) {
        meter->setPeakHoldTimeMs(200);
    } else if (settings.peakDecayRate == QLatin1String("Slow")) {
        meter->setPeakHoldTimeMs(1000);
    } else {
        meter->setPeakHoldTimeMs(500);
    }
}

SMeterSettingsDialog::SMeterSettingsDialog(const Settings& settings, const SMeterWidget* live,
                                           QWidget* parent)
    : CanonWindow(tr("S-Meter Settings"), parent)
    , m_settings(settings)
    , m_live(live)
{
    setObjectName(QStringLiteral("sMeterSettingsDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);
    setReturnClicksDefault(false);
    setGeometryKey(QStringLiteral("SMeterSettingsGeometry"));
    theme::setContainer(this, QStringLiteral("canon/sMeterSettings"));
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] {
        return GeniusSetup::styleSheet()
             + QStringLiteral("QScrollArea, QWidget#sMeterSettingsPage { background: transparent;"
                              " border: none; }");
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(8);
    root->addWidget(makeCanonHeader(tr("S-Meter Settings")));

    auto* page = new QWidget;
    page->setObjectName(QStringLiteral("sMeterSettingsPage"));
    auto* rows = new QVBoxLayout(page);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(6);

    // Face theme
    const QStringList themeNames{tr("Aether default"), tr("Classic warm"),
                                 tr("Dark-room uplight"), tr("Graphite dark"),
                                 tr("Canon light")};
    QVector<Choice> choices;
    for (int i = 0; i < Codec::faceThemeItems().size(); ++i) {
        const QString id = Codec::faceThemeItems().at(i);
        choices.append({id, themeNames.value(i, id), id == settings.faceTheme,
                        [id](Settings& s) { s.faceTheme = id; }});
    }
    rows->addWidget(buildGroup(tr("Face theme"), QStringLiteral("face"), choices, Readings::Live));

    // How many scales and needles, on any face theme; and the receive reading
    auto* pair = new QHBoxLayout;
    pair->setSpacing(8);
    choices = {
        {QStringLiteral("standard"), tr("Standard"), !settings.multiScale,
         [](Settings& s) { s.multiScale = false; }},
        {QStringLiteral("multi"), tr("Multi-scale"), settings.multiScale && !settings.allNeedles,
         [](Settings& s) { s.multiScale = true; s.allNeedles = false; }},
        {QStringLiteral("multiNeedles"), tr("Multi-scale, all needles"),
         settings.multiScale && settings.allNeedles,
         [](Settings& s) { s.multiScale = true; s.allNeedles = true; }},
    };
    pair->addWidget(buildGroup(tr("Scales"), QStringLiteral("scales"), choices, Readings::Live));
    choices.clear();
    for (int i = 0; i < Codec::rxMeterItems().size(); ++i) {
        const QString& name = Codec::rxMeterItems().at(i);
        choices.append({name, name, i == settings.rxSelect, [i](Settings& s) { s.rxSelect = i; }});
    }
    pair->addWidget(buildGroup(tr("RX Select"), QStringLiteral("rx"), choices, Readings::Receive));
    rows->addLayout(pair);

    // The scale the needle reads on transmit
    choices.clear();
    for (int i = 0; i < Codec::txMeterItems().size(); ++i) {
        const QString& name = Codec::txMeterItems().at(i);
        const QString label = name == QLatin1String("Id") ? tr("Id (PA current)")
            : name == QLatin1String("Vd") ? tr("Vd (PA voltage)") : name;
        choices.append({name, label, i == settings.txSelect, [i](Settings& s) { s.txSelect = i; }});
    }
    QWidget* const txGroup =
        buildGroup(tr("TX Select"), QStringLiteral("tx"), choices, Readings::Transmit);
    m_txButtons = txGroup->findChildren<QRadioButton*>();
    rows->addWidget(txGroup);

    // The held-peak line, and how fast it falls: previewed with Peak Hold on, or
    // there is none.
    auto* last = new QHBoxLayout;
    last->setSpacing(8);
    choices = {
        {QStringLiteral("off"), tr("Off"), !settings.peakHoldEnabled,
         [](Settings& s) { s.peakHoldEnabled = false; }},
        {QStringLiteral("on"), tr("Enabled"), settings.peakHoldEnabled,
         [](Settings& s) { s.peakHoldEnabled = true; }},
    };
    last->addWidget(buildGroup(tr("Peak Hold"), QStringLiteral("peakHold"), choices, Readings::Receive));
    choices.clear();
    for (const QString& rate : Codec::decayItems()) {
        choices.append({rate, rate, rate == settings.peakDecayRate,
                        [rate](Settings& s) { s.peakDecayRate = rate; }});
    }
    last->addWidget(buildGroup(tr("Decay speed"), QStringLiteral("decay"), choices, Readings::Receive,
                               [](Settings& s) { s.peakHoldEnabled = true; }));
    rows->addLayout(last);
    auto* foot = new QHBoxLayout;
    auto* note = new QLabel(tr("The pictures show your radio's live readings; the TX Select ones move "
                               "when you transmit. Decay speed sets how fast the Peak Hold line "
                               "falls, and has no effect while Peak Hold is off."));
    note->setWordWrap(true);
    auto* reset = new QPushButton(tr("Reset Peak Hold"));
    reset->setObjectName(QStringLiteral("sMeterResetPeakHold"));
    reset->setAccessibleDescription(tr("Clears the peak held on the S-Meter"));
    reset->setToolTip(reset->accessibleDescription());
    connect(reset, &QPushButton::clicked, this, &SMeterSettingsDialog::resetPeakRequested);
    foot->addWidget(note, 1);
    foot->addWidget(reset);
    rows->addLayout(foot);
    rows->addStretch(1);

    auto* scroll = new QScrollArea;
    scroll->setObjectName(QStringLiteral("sMeterSettingsScroll"));
    scroll->setAccessibleName(tr("S-Meter settings"));
    scroll->setWidgetResizable(true);
    scroll->setFocusPolicy(Qt::NoFocus);
    scroll->setWidget(page);
    scroll->viewport()->setAutoFillBackground(false);
    page->setAutoFillBackground(false);
    root->addWidget(scroll, 1);

    setMinimumSize(520, 360);
    const QScreen* display = parent ? parent->screen() : screen();
    resize(QSize(1110, 940).boundedTo(display->availableSize() - QSize(40, 40)));

    m_mirrorTimer.setInterval(kPreviewFrameMs);
    connect(&m_mirrorTimer, &QTimer::timeout, this, &SMeterSettingsDialog::mirrorLiveMeter);
    connect(this, &SMeterSettingsDialog::resetPeakRequested, this, [this] {
        for (const Preview& preview : std::as_const(m_previews)) {
            preview.meter->resetPeak();
        }
    });
    refreshPreviews();
    mirrorLiveMeter();
}

QWidget* SMeterSettingsDialog::buildGroup(const QString& title, const QString& id,
                                          const QVector<Choice>& choices, Readings readings,
                                          const Change& previewWith)
{
    auto* box = new QGroupBox(title);
    auto* grid = new QGridLayout(box);
    grid->setContentsMargins(10, 8, 10, 10);
    grid->setSpacing(10);
    auto* group = new QButtonGroup(box);

    for (const Choice& choice : choices) {
        auto* button = new QRadioButton(choice.label);
        button->setObjectName(QStringLiteral("sMeter_%1_%2").arg(id, choice.id));
        button->setAccessibleName(tr("%1: %2").arg(title, choice.label));
        button->setChecked(choice.selected);
        group->addButton(button);

        auto* meter = new SMeterWidget;
        meter->setFocusPolicy(Qt::NoFocus);
        auto* picture = new MeterPicture(meter);
        picture->setObjectName(QStringLiteral("sMeterPreview_%1_%2").arg(id, choice.id));
        picture->setAccessibleName(tr("Preview of %1: %2").arg(title, choice.label));
        picture->setAccessibleDescription(tr("Shows the radio's live readings"));
        const Change change = choice.change;
        m_previews.append({meter,
                           [change, previewWith](Settings& s) {
                               if (previewWith) {
                                   previewWith(s);
                               }
                               change(s);
                           },
                           readings});
        const int place = grid->count();
        grid->addWidget(new ChoiceCard(button, picture), place / kColumns, place % kColumns);

        connect(button, &QRadioButton::toggled, this, [this, change](bool on) {
            if (on) {
                change(m_settings);
                refreshPreviews();
                emit settingsChanged(m_settings);
            }
        });
    }
    grid->setColumnStretch(kColumns, 1);
    return box;
}

void SMeterSettingsDialog::refreshPreviews()
{
    for (const Preview& preview : std::as_const(m_previews)) {
        Settings shown = m_settings;
        preview.change(shown);
        applyTo(preview.meter, shown);
    }
    updateAvailability();
}

void SMeterSettingsDialog::updateAvailability()
{
    const auto offer = [](QRadioButton* button, const QString& whyNot) {
        button->setEnabled(whyNot.isEmpty());
        button->setAccessibleDescription(whyNot);
        button->parentWidget()->setToolTip(whyNot);   // a disabled button shows none itself
    };
    const QString lacking = tr("The connected radio doesn't report this.");
    for (int i = 0; i < m_txButtons.size(); ++i) {
        const QString name = Codec::txMeterItems().at(i);
        QString why;
        if (name == QLatin1String("Level")) {
            if (m_settings.multiScale) {
                why = tr("The multi-scale meter has no level scale; it shows power instead.");
            }
        } else if ((name == QLatin1String("Compression") && !m_support.compression)
                   || (name == QLatin1String("ALC") && !m_support.alc)
                   || (name == QLatin1String("Id") && !m_support.current)
                   || (name == QLatin1String("Vd") && !m_support.voltage)) {
            why = lacking;
        }
        offer(m_txButtons.at(i), why);
    }
}

void SMeterSettingsDialog::mirrorLiveMeter()
{
    if (!m_live) {
        return;
    }
    if (m_support != m_live->scaleSupport()) {
        m_support = m_live->scaleSupport();
        updateAvailability();
    }
    for (const Preview& preview : std::as_const(m_previews)) {
        const bool transmitting = preview.readings == Readings::Live
            ? m_live->isTransmitting() : preview.readings == Readings::Transmit;
        preview.meter->mirrorReadings(*m_live, transmitting);
    }
}

void SMeterSettingsDialog::showEvent(QShowEvent* event)
{
    CanonWindow::showEvent(event);
    m_mirrorTimer.start();
}

void SMeterSettingsDialog::hideEvent(QHideEvent* event)
{
    m_mirrorTimer.stop();
    CanonWindow::hideEvent(event);
}

} // namespace AetherSDR
