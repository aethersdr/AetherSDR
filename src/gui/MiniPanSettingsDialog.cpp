#include "MiniPanSettingsDialog.h"

#include "CanonIndicators.h"
#include "FftTraceDecomb.h"
#include "FftTraceSmoothing.h"
#include "FramelessResizer.h"
#include "GeniusSetup.h"
#include "GuardedSlider.h"
#include "MiniPanApplet.h"
#include "MiniPanScope.h"
#include "core/ThemeManager.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QColorDialog>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>

namespace AetherSDR {

namespace {

const QString kTraceToken = QStringLiteral("color.spectrum.trace");
const QString kPeakToken = QStringLiteral("color.spectrum.peakHold");
constexpr int kSwatchPx = 14;

QString offOr(int v, const QString& text)
{
    return v == 0 ? MiniPanSettingsDialog::tr("Off") : text;
}

} // namespace

void MiniPanSettingsDialog::open(MiniPanApplet* applet, QWidget* owner)
{
    auto* window = owner->findChild<MiniPanSettingsDialog*>(QString(),
                                                           Qt::FindDirectChildrenOnly);
    if (!window) {
        window = new MiniPanSettingsDialog(applet, owner);
    }
    window->showAndActivate();
}

MiniPanSettingsDialog::MiniPanSettingsDialog(MiniPanApplet* applet, QWidget* parent)
    : CanonWindow(tr("Mini-Pan Settings"), parent)
    , m_applet(applet)
{
    setObjectName(QStringLiteral("miniPanSettingsDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);
    setReturnClicksDefault(false);
    setGeometryStore(&MiniPanSettings::windowGeometry, &MiniPanSettings::setWindowGeometry);
    theme::setContainer(this, QStringLiteral("canon/miniPanSettings"));
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] { return GeniusSetup::styleSheet(); });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(8);
    root->addWidget(makeCanonHeader(tr("Mini-Pan Settings")));

    // View
    auto* viewBox = new QGroupBox(tr("View"));
    auto* view = new QHBoxLayout(viewBox);
    auto* spans = new QButtonGroup(viewBox);
    const auto makeSpan = [&](const QString& label, const QString& id, double kHz) {
        auto* button = new QRadioButton(label);
        button->setObjectName(id);
        button->setAccessibleName(tr("Span %1").arg(label));
        spans->addButton(button);
        view->addWidget(button);
        connect(button, &QRadioButton::toggled, this, [this, kHz](bool on) {
            if (on && m_applet) {
                m_applet->chooseSpanKHz(kHz);
            }
        });
        return button;
    };
    m_spanClose = makeSpan(tr("±3 kHz"), QStringLiteral("miniPanSpanClose"),
                           MiniPanSettings::kSpanCloseKHz);
    m_spanNarrow = makeSpan(tr("±5 kHz"), QStringLiteral("miniPanSpanNarrow"),
                            MiniPanSettings::kSpanNarrowKHz);
    m_spanWide = makeSpan(tr("±10 kHz"), QStringLiteral("miniPanSpanWide"),
                          MiniPanSettings::kSpanWideKHz);
    view->addSpacing(16);
    m_heatMap = makeToggle(tr("Heat Map"), QStringLiteral("miniPanHeatMap"),
                           tr("Colors the trace by signal strength instead of one color."),
                           &Display::heatMap);
    m_grid = makeToggle(tr("Grid"), QStringLiteral("miniPanGrid"),
                        tr("Shows the dB grid lines."), &Display::grid);
    view->addWidget(m_heatMap);
    view->addWidget(m_grid);
    view->addStretch(1);
    root->addWidget(viewBox);

    // Trace
    auto* traceBox = new QGroupBox(tr("Averaging and smoothing"));
    auto* trace = new QGridLayout(traceBox);
    trace->setColumnStretch(2, 1);
    const auto number = [](int v) { return QString::number(v); };

    m_weighted = makeToggle(tr("Wt Avg"), QStringLiteral("miniPanWeightedAverage"),
                            tr("Averages in dB instead of power. The trace settles sooner "
                               "after a signal stops, and the noise floor reads slightly lower. "
                               "Has no effect while FFT AVG is off."),
                            &Display::weightedAverage);
    m_average = addRow(trace, tr("FFT AVG:"), QStringLiteral("miniPanAverage"), 0, 100,
                       tr("Averages the mini-pan over time. Higher is smoother but slower to "
                          "react.\nThis adds to the main pan's FFT AVG, which is already in the "
                          "data the mini-pan receives. Set that to 0 for full control here."),
                       [](int v) { return offOr(v, QString::number(v)); },
                       [](Display& d, int v) { d.average = v; }, m_weighted);
    m_fps = addRow(trace, tr("FFT FPS:"), QStringLiteral("miniPanFps"), 5, 60,
                   tr("The most frames per second the mini-pan draws. It cannot draw faster than "
                      "the main pan's FFT FPS."),
                   number, [](Display& d, int v) { d.fps = v; });
    m_smooth = addRow(trace, tr("FFT Smooth:"), QStringLiteral("miniPanSmooth"), 0,
                      kFftSmoothingMaxHalfWidthPx,
                      tr("Smooths the trace across frequency, averaging each point with its "
                         "neighbors up to this many mini-pan pixels either side."),
                      [](int v) { return offOr(v, tr("%1 px").arg(v)); },
                      [](Display& d, int v) { d.smoothPx = v; });
    m_decomb = addRow(trace, tr("De-comb Hz:"), QStringLiteral("miniPanDecomb"), 0,
                      kFftDecombMaxHz,
                      tr("Draws a smooth curve over the comb of voice harmonics on an SSB signal. "
                         "The value is the widest harmonic spacing removed; 300 covers most "
                         "voices."),
                      [](int v) { return offOr(v, QString::number(v)); },
                      [](Display& d, int v) { d.decombHz = v; });
    m_decomb->setSingleStep(10);
    m_decomb->setPageStep(50);
    root->addWidget(traceBox);

    // Appearance
    auto* lookBox = new QGroupBox(tr("Trace and scale"));
    auto* look = new QGridLayout(lookBox);
    look->setColumnStretch(2, 1);
    m_lineColor = makeColorButton(tr("FFT line color"), QStringLiteral("miniPanLineColor"),
                                  &Display::lineColor, kTraceToken);
    m_line = addRow(look, tr("FFT Line:"), QStringLiteral("miniPanLineWidth"), 0, 10,
                    tr("Trace thickness in pixels."),
                    [](int v) { return offOr(v, QString::number(v * 0.5, 'f', 1)); },
                    [](Display& d, int v) { d.lineWidth = v * 0.5f; }, m_lineColor);
    m_fillColor = makeColorButton(tr("FFT fill color"), QStringLiteral("miniPanFillColor"),
                                  &Display::fillColor, kTraceToken);
    m_fill = addRow(look, tr("FFT Fill:"), QStringLiteral("miniPanFill"), 0, 100,
                    tr("Fill opacity under the trace."), number,
                    [](Display& d, int v) { d.fillPercent = v; }, m_fillColor);
    m_peakHold = makeToggle(tr("On"), QStringLiteral("miniPanPeakHold"),
                            tr("Draws a line at the highest recent level on each frequency. Turn "
                               "it off and on again to clear the peaks."),
                            &Display::peakHold);
    m_peakHold->setAccessibleName(tr("Peak hold line"));
    m_peakColor = makeColorButton(tr("Peak hold color"), QStringLiteral("miniPanPeakColor"),
                                  &Display::peakColor, kPeakToken);
    auto* peakLead = new QWidget;
    auto* peakLeadRow = new QHBoxLayout(peakLead);
    peakLeadRow->setContentsMargins(0, 0, 0, 0);
    peakLeadRow->addWidget(m_peakColor);
    peakLeadRow->addWidget(m_peakHold);
    m_peakDecay = addRow(look, tr("Peak Hold:"), QStringLiteral("miniPanPeakDecay"), 0, 60,
                         tr("How fast the peak line falls, in dB per second. At Hold it never "
                            "falls."),
                         [](int v) { return v == 0 ? tr("Hold") : tr("%1 dB/s").arg(v); },
                         [](Display& d, int v) { d.peakDecayDbPerSec = v; }, peakLead);
    m_peakDecay->setAccessibleName(tr("Peak hold decay"));
    m_scaleMaxFixed = makeToggle(tr("Fixed"), QStringLiteral("miniPanScaleMaxFixed"),
                                 tr("Uses the Max Scale level set here. While off, the top of the "
                                    "mini-pan follows the main pan's dBm scale."),
                                 nullptr);
    connect(m_scaleMaxFixed, &QCheckBox::toggled, this, [this](bool on) {
        change([&](Display& d) {
            d.scaleMaxFixed = on;
            if (on) {   // no jump from the scale on screen
                d.scaleMaxDbm = std::clamp(qRound(m_applet->scope()->maxDbm()),
                                           MiniPanSettings::kScaleMaxLowDbm,
                                           MiniPanSettings::kScaleMaxHighDbm);
            }
        });
    });
    m_scaleMaxFixed->setAccessibleName(tr("Fixed maximum scale"));
    m_scaleMax = addRow(look, tr("Max Scale:"), QStringLiteral("miniPanScaleMax"),
                        MiniPanSettings::kScaleMaxLowDbm, MiniPanSettings::kScaleMaxHighDbm,
                        tr("The signal level at the top of the mini-pan, in dBm. Lower it to make "
                           "weak signals taller. Moving it turns on Fixed."),
                        [](int v) { return tr("%1 dBm").arg(v); },
                        [](Display& d, int v) {
                            d.scaleMaxDbm = v;
                            d.scaleMaxFixed = true;
                        }, m_scaleMaxFixed);
    m_floorAuto = makeToggle(tr("Auto"), QStringLiteral("miniPanFloorAuto"),
                             tr("Keeps the noise floor at the height set by FFT Floor. While off, "
                                "the bottom of the mini-pan follows the main pan's dBm scale."),
                             &Display::floorAuto);
    m_floorAuto->setAccessibleName(tr("Automatic FFT floor"));
    m_floor = addRow(look, tr("FFT Floor:"), QStringLiteral("miniPanFloor"), 1, 99,
                     tr("Where the noise floor sits, in percent down from the top."), number,
                     [](Display& d, int v) { d.floorPosition = v; }, m_floorAuto);
    root->addWidget(lookBox);

    auto* foot = new QHBoxLayout;
    auto* reset = new QPushButton(tr("Reset to Defaults"));
    reset->setObjectName(QStringLiteral("miniPanResetDefaults"));
    reset->setAccessibleDescription(tr("Resets every mini-pan setting here, including the span."));
    reset->setToolTip(reset->accessibleDescription());
    connect(reset, &QPushButton::clicked, this, [this]() {
        if (m_applet) {
            m_applet->chooseSpanKHz(MiniPanSettings::kSpanNarrowKHz);
            m_applet->setDisplaySettings({});
        }
    });
    foot->addStretch(1);
    foot->addWidget(reset);
    root->addLayout(foot);
    root->addStretch(1);

    connect(applet, &MiniPanApplet::displaySettingsChanged, this, &MiniPanSettingsDialog::refresh);
    connect(applet->scope(), &MiniPanScope::dbmRangeChanged, this, [this]() {
        if (m_applet && !m_applet->displaySettings().scaleMaxFixed) {
            syncScaleMax();
        }
    });
    connect(applet, &MiniPanApplet::spanChanged, this, &MiniPanSettingsDialog::refresh);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, &MiniPanSettingsDialog::refresh);
    refresh();

    setMinimumWidth(440);
    resize(500, sizeHint().height());
}

QSlider* MiniPanSettingsDialog::addRow(
    QGridLayout* grid, const QString& label, const QString& id, int lo, int hi,
    const QString& description, const std::function<QString(int)>& text,
    const std::function<void(Display&, int)>& edit, QWidget* lead)
{
    const int row = grid->rowCount();
    auto* title = new QLabel(label);
    title->setToolTip(description);
    grid->addWidget(title, row, 0);
    if (lead) {
        grid->addWidget(lead, row, 1);
    }

    auto* slider = new GuardedSlider(Qt::Horizontal);
    slider->setObjectName(id);
    slider->setRange(lo, hi);
    slider->setAccessibleName(QString(label).remove(QLatin1Char(':')));
    slider->setAccessibleDescription(description);
    slider->setToolTip(description);
    slider->setDragValueFormatter(text);
    title->setBuddy(slider);
    grid->addWidget(slider, row, lead ? 2 : 1, 1, lead ? 1 : 2);

    auto* value = new QLabel;
    value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    value->setMinimumWidth(value->fontMetrics().horizontalAdvance(QStringLiteral("-120 dBm")));
    grid->addWidget(value, row, 3);

    connect(slider, &QSlider::valueChanged, this, [this, edit](int v) {
        change([&](Display& d) { edit(d, v); });
    });
    const auto showValue = [value, slider, text]() { value->setText(text(slider->value())); };
    connect(this, &MiniPanSettingsDialog::refreshed, value, showValue);
    connect(this, &MiniPanSettingsDialog::scaleMaxShown, value, showValue);
    return slider;
}

QCheckBox* MiniPanSettingsDialog::makeToggle(const QString& label, const QString& id,
                                             const QString& description, bool Display::*field)
{
    auto* box = new QCheckBox(label);
    box->setObjectName(id);
    box->setAccessibleDescription(description);
    box->setToolTip(description);
    if (field) {
        connect(box, &QCheckBox::toggled, this, [this, field](bool on) {
            change([&](Display& d) { d.*field = on; });
        });
    }
    return box;
}

QPushButton* MiniPanSettingsDialog::makeColorButton(const QString& name, const QString& id,
                                                    QColor Display::*field,
                                                    const QString& themeToken)
{
    auto* button = new QPushButton;
    button->setObjectName(id);
    button->setAccessibleName(name);
    button->setIconSize(QSize(kSwatchPx, kSwatchPx));
    connect(button, &QPushButton::clicked, this, [this, name, field, themeToken]() {
        if (!m_applet) {
            return;
        }
        const QColor current = m_applet->displaySettings().*field;
        auto* picker = new QColorDialog(
            current.isValid() ? current
                              : ThemeManager::instance().color(
                                    m_applet->scope(), themeToken),
            this);
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setOption(QColorDialog::DontUseNativeDialog);
        picker->setWindowTitle(name);
        connect(picker, &QColorDialog::colorSelected, this, [this, field](const QColor& c) {
            change([&](Display& d) { d.*field = c; });
        });
        picker->open();
    });
    return button;
}

void MiniPanSettingsDialog::change(const std::function<void(Display&)>& edit)
{
    if (!m_applet) {
        return;
    }
    Display d = m_applet->displaySettings();
    edit(d);
    m_applet->setDisplaySettings(d);   // comes back through refresh()
}

// While Max Scale is not fixed, its slider shows the scale on screen.
void MiniPanSettingsDialog::syncScaleMax()
{
    const Display d = m_applet->displaySettings();
    const QSignalBlocker blocker(m_scaleMax);
    m_scaleMax->setValue(d.scaleMaxFixed ? d.scaleMaxDbm : qRound(m_applet->scope()->maxDbm()));
    emit scaleMaxShown();
}

void MiniPanSettingsDialog::refresh()
{
    if (!m_applet) {
        return;
    }
    const Display d = m_applet->displaySettings();
    const auto check = [](QAbstractButton* button, bool on) {
        const QSignalBlocker blocker(button);
        button->setChecked(on);
    };
    const auto slide = [](QSlider* slider, int v) {
        const QSignalBlocker blocker(slider);
        slider->setValue(v);
    };
    const auto swatch = [this](QPushButton* button, const QColor& color, const QString& themeToken) {
        const QColor shown = color.isValid() ? color
            : ThemeManager::instance().color(m_applet->scope(), themeToken);
        QPixmap pixmap(kSwatchPx, kSwatchPx);
        pixmap.fill(shown);
        button->setIcon(pixmap);
        button->setAccessibleDescription(shown.name());
        button->setToolTip(tr("%1: %2").arg(button->accessibleName(), shown.name()));
    };

    const double span = m_applet->spanKHz();
    check(qFuzzyCompare(span, MiniPanSettings::kSpanWideKHz) ? m_spanWide
          : qFuzzyCompare(span, MiniPanSettings::kSpanCloseKHz) ? m_spanClose : m_spanNarrow,
          true);
    check(m_heatMap, d.heatMap);
    check(m_grid, d.grid);
    check(m_weighted, d.weightedAverage);
    check(m_floorAuto, d.floorAuto);
    slide(m_average, d.average);
    slide(m_fps, d.fps);
    slide(m_smooth, d.smoothPx);
    slide(m_decomb, d.decombHz);
    slide(m_line, qRound(d.lineWidth * 2.0f));
    slide(m_fill, d.fillPercent);
    slide(m_floor, d.floorPosition);
    check(m_scaleMaxFixed, d.scaleMaxFixed);
    syncScaleMax();
    check(m_peakHold, d.peakHold);
    slide(m_peakDecay, d.peakDecayDbPerSec);
    m_peakDecay->setEnabled(d.peakHold);
    m_peakDecay->setAccessibleDescription(
        d.peakHold ? m_peakDecay->toolTip() : tr("Turn on Peak Hold to set how fast it falls."));
    m_floor->setEnabled(d.floorAuto);
    m_floor->setAccessibleDescription(
        d.floorAuto ? m_floor->toolTip()
                    : tr("Turn on Auto to set where the noise floor sits."));
    swatch(m_lineColor, d.lineColor, kTraceToken);
    swatch(m_fillColor, d.fillColor, kTraceToken);
    swatch(m_peakColor, d.peakColor, kPeakToken);
    emit refreshed();
}

} // namespace AetherSDR
