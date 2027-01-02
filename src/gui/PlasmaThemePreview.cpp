#include "PlasmaThemePreview.h"

#include "GuardedSlider.h"
#include "PlasmaArtwork.h"
#include "PlasmaStyle.h"
#include "core/ThemeManager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRadioButton>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <random>

namespace AetherSDR {
namespace {

constexpr int kControlHeight = 22;
constexpr int kFrameInset = 40;   // room for the shadow and the sample behind it
constexpr int kMotionIntervalMs = 16;

// A made-up spectrum and waterfall, so see-through panels have something like
// the real app behind them. The same picture every time.
void paintSampleSpectrum(QPainter* painter, const QSize& size)
{
    const ThemeManager& theme = ThemeManager::instance();
    painter->fillRect(QRect(QPoint(), size), theme.color(QStringLiteral("color.background.app")));

    std::mt19937 random(7);
    const auto noise = [&random] { return static_cast<double>(random() % 1000) / 1000.0; };
    struct Signal { double at; double width; double level; };
    static constexpr std::array signalList{
        Signal{0.03, 0.010, 0.8}, Signal{0.14, 0.030, 0.6}, Signal{0.27, 0.006, 1.0},
        Signal{0.38, 0.035, 0.7}, Signal{0.52, 0.008, 0.9}, Signal{0.63, 0.030, 0.8},
        Signal{0.78, 0.006, 1.0}, Signal{0.87, 0.030, 0.6}, Signal{0.97, 0.012, 0.9}};
    const auto level = [&](int x) {
        double strongest = 0.0;
        for (const Signal& s : signalList) {
            const double d = (x / static_cast<double>(size.width()) - s.at) / s.width;
            strongest = std::max(strongest, s.level * std::exp(-d * d));
        }
        return std::min(1.0, 0.12 + 0.14 * noise() + 0.74 * strongest);
    };

    const int split = size.height() * 2 / 5;
    QPainterPath trace(QPointF(0, split));
    for (int x = 0; x <= size.width(); x += 2) {
        trace.lineTo(x, split - level(x) * split * 0.9);
    }
    trace.lineTo(size.width(), split);
    QColor line = theme.color(QStringLiteral("color.spectrum.trace"));
    QColor fill = line;
    fill.setAlphaF(0.35F);
    painter->fillPath(trace, fill);
    painter->setPen(line);
    painter->drawPath(trace);

    QImage scale(256, 1, QImage::Format_RGB32);
    QLinearGradient across(0, 0, scale.width(), 0);
    const QBrush colormap = theme.brush(QStringLiteral("color.waterfall.colormap.default"));
    if (colormap.gradient()) {
        across.setStops(colormap.gradient()->stops());
    }
    QPainter(&scale).fillRect(scale.rect(), across);
    QImage waterfall(std::max(1, size.width()), std::max(1, size.height() - split),
                     QImage::Format_RGB32);
    for (int y = 0; y < waterfall.height(); ++y) {
        for (int x = 0; x < waterfall.width(); ++x) {
            waterfall.setPixel(x, y, scale.pixel(qRound(level(x) * 255), 0));
        }
    }
    painter->drawImage(0, split, waterfall);
}

} // namespace

PlasmaThemePreview::PlasmaThemePreview()
{
    setObjectName(QStringLiteral("PlasmaThemePreview"));
    setWindowTitle(tr("KDE Theme Preview"));
    setAttribute(Qt::WA_QuitOnClose, false);   // closing the main window still quits
    QFont ui = font();   // fonts stay AetherSDR's own
    ui.setFamilies(ThemeManager::instance().font(QStringLiteral("font.family.ui")).families());
    setFont(ui);
    buildControls();
}

PlasmaThemePreview::~PlasmaThemePreview()
{
    // The children outlive m_style, and would paint or unpolish through it.
    for (QWidget* child : findChildren<QWidget*>()) {
        child->setStyle(nullptr);
    }
    setStyle(nullptr);
}

void PlasmaThemePreview::buildControls()
{
    auto* layout = new QVBoxLayout(this);
    constexpr int side = kFrameInset + 16;
    layout->setContentsMargins(side, side - 4, side, side - 4);
    layout->setSpacing(12);

    m_title = new QLabel(tr("No theme open"));
    m_title->setObjectName(QStringLiteral("themePreviewTitle"));
    QFont titleFont = m_title->font();
    titleFont.setPixelSize(16);
    titleFont.setWeight(QFont::DemiBold);
    m_title->setFont(titleFont);
    layout->addWidget(m_title);
    auto* note = new QLabel(tr("These controls are samples. They do not change the radio."));
    layout->addWidget(note);

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(10);
    grid->setColumnStretch(1, 1);
    layout->addLayout(grid);
    int row = 0;
    const auto addRow = [&](const QString& name, QWidget* control) {
        auto* label = new QLabel(name);
        label->setBuddy(control);
        control->setAccessibleName(tr("Sample: %1").arg(name));
        grid->addWidget(label, row, 0);
        grid->addWidget(control, row++, 1);
    };
    const auto addGroup = [&](const QString& name, const QList<QWidget*>& controls) {
        auto* line = new QHBoxLayout;
        line->setSpacing(6);
        for (QWidget* control : controls) {
            line->addWidget(control);
        }
        grid->addWidget(new QLabel(name), row, 0);
        grid->addLayout(line, row++, 1);
    };
    const auto button = [](const QString& text, bool checkable, bool checked, bool enabled) {
        auto* b = new QPushButton(text);
        b->setFixedHeight(kControlHeight);
        b->setCheckable(checkable);
        b->setChecked(checked);
        b->setEnabled(enabled);
        b->setAttribute(Qt::WA_Hover);
        return b;
    };

    addGroup(tr("Buttons"), {button(tr("Normal"), false, false, true),
                             button(tr("Disabled"), false, false, false)});
    addGroup(tr("Toggles"), {button(tr("NB"), true, true, true),
                             button(tr("NR"), true, false, true),
                             button(tr("ANF"), true, true, true),
                             button(tr("APF"), true, false, true)});

    auto* frequency = new QLineEdit(QStringLiteral("14.074.000"));
    frequency->setFixedHeight(kControlHeight + 4);
    frequency->setAttribute(Qt::WA_Hover);
    addRow(tr("Text field"), frequency);
    auto* empty = new QLineEdit;
    empty->setPlaceholderText(tr("Placeholder text"));
    empty->setFixedHeight(kControlHeight + 4);
    empty->setAttribute(Qt::WA_Hover);
    addRow(tr("Empty field"), empty);

    auto* mode = new QComboBox;
    mode->addItems({QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("CW"),
                    QStringLiteral("AM"), QStringLiteral("DIGU")});
    mode->setFixedHeight(kControlHeight + 4);
    mode->setAttribute(Qt::WA_Hover);
    addRow(tr("Drop-down"), mode);

    const auto slider = [](int value, bool enabled) {
        auto* s = new GuardedSlider(Qt::Horizontal);
        s->setRange(0, 100);
        s->setValue(value);
        s->setEnabled(enabled);
        s->setAttribute(Qt::WA_Hover);
        return s;
    };
    addRow(tr("Slider"), slider(60, true));
    addRow(tr("Disabled slider"), slider(35, false));
    GuardedSlider* moving = slider(0, true);
    moving->setObjectName(QStringLiteral("themePreviewMovingSlider"));
    addRow(tr("Moving slider"), moving);

    auto* on = new QCheckBox(tr("On"));
    on->setChecked(true);
    addGroup(tr("Checkboxes"), {on, new QCheckBox(tr("Off"))});
    auto* first = new QRadioButton(tr("First"));
    first->setChecked(true);
    addGroup(tr("Radio buttons"), {first, new QRadioButton(tr("Second"))});

    m_transparency = slider(0, false);
    m_transparency->setObjectName(QStringLiteral("themePreviewTransparency"));
    m_transparency->setToolTip(tr("How much the panel shows of what is behind it. "
                                  "0% is solid and 100% is clear."));
    m_transparencyValue = new QLabel(tr("%1%").arg(0));
    m_transparencyValue->setObjectName(QStringLiteral("themePreviewTransparencyValue"));
    m_transparencyValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_transparencyValue->setMinimumWidth(
        m_transparencyValue->fontMetrics().horizontalAdvance(tr("%1%").arg(100)));
    m_transparencyReset = button(tr("Theme default"), false, false, false);
    m_transparencyReset->setObjectName(QStringLiteral("themePreviewTransparencyReset"));
    addGroup(tr("Transparency"), {m_transparency, m_transparencyValue, m_transparencyReset});
    m_transparency->setAccessibleName(tr("Panel transparency"));
    connect(m_transparency, &QSlider::valueChanged, this, [this](int percent) {
        m_transparencyValue->setText(tr("%1%").arg(percent));
        m_background = QPixmap();
        update();
    });
    connect(m_transparencyReset, &QPushButton::clicked,
            this, &PlasmaThemePreview::resetTransparency);

    auto* bottom = new QHBoxLayout;
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("themePreviewStatus"));
    m_status->setWordWrap(true);
    bottom->addWidget(m_status, 1);
    auto* motion = button(tr("Animate"), true, false, true);
    motion->setObjectName(QStringLiteral("themePreviewAnimate"));
    bottom->addWidget(motion);
    auto* open = button(tr("Open theme…"), false, false, true);
    open->setObjectName(QStringLiteral("themePreviewOpen"));
    bottom->addWidget(open);
    layout->addLayout(bottom);
    setMinimumWidth(560);

    // A worst case for speed tests: one themed control repainting every frame.
    m_motion = new QTimer(this);
    m_motion->setInterval(kMotionIntervalMs);
    connect(m_motion, &QTimer::timeout, this, [moving] {
        moving->setValue(moving->value() >= moving->maximum() ? moving->minimum()
                                                              : moving->value() + 1);
    });
    connect(motion, &QPushButton::toggled, this, [this](bool running) {
        running ? m_motion->start() : m_motion->stop();
        updateStatus();
    });
    connect(open, &QPushButton::clicked, this, &PlasmaThemePreview::chooseTheme);
}

void PlasmaThemePreview::chooseTheme()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open a KDE theme"), QString(),
        tr("KDE themes (*.tar.gz *.tgz *.tar.xz *.txz *.zip *.colors)"));
    if (!path.isEmpty()) {
        openTheme(path);
    }
}

bool PlasmaThemePreview::openTheme(const QString& path)
{
    QString error;
    std::optional<PlasmaThemePackage> theme = PlasmaThemePackage::load(path, &error);
    if (!theme) {
        // The theme already showing stays.
        m_status->setText(error);
        return false;
    }
    if (!theme->colors().isValid()) {
        theme->setColors(PlasmaColorScheme::fromTokens([](const QString& token) {
            return ThemeManager::instance().color(token);
        }));
    }
    m_artwork = std::make_shared<PlasmaArtwork>(std::move(*theme));
    auto style = std::make_unique<PlasmaStyle>(m_artwork);
    style->apply(this);
    m_background = QPixmap();
    m_transparency->setEnabled(true);
    m_transparencyReset->setEnabled(true);
    resetTransparency();
    m_style = std::move(style);   // after apply(): nothing uses the old one now

    const PlasmaThemePackage& opened = m_artwork->theme();
    m_title->setText(opened.author().isEmpty()
                         ? opened.name()
                         : tr("%1 by %2").arg(opened.name(), opened.author()));
    update();
    // Once the first paint has drawn the artwork.
    QTimer::singleShot(250, this, &PlasmaThemePreview::updateStatus);
    return true;
}

void PlasmaThemePreview::resetTransparency()
{
    m_transparency->setValue(qRound(m_artwork->panelTransparency() * 100));
}

void PlasmaThemePreview::updateStatus()
{
    if (!m_artwork) {
        return;
    }
    m_status->setText(
        m_artwork->theme().hasArtwork()
            ? tr("%1 images in %2 ms, panel in %3 ms")
                  .arg(m_artwork->renderedCount())
                  .arg(static_cast<double>(m_artwork->renderNanoseconds()) / 1e6, 0, 'f', 1)
                  .arg(static_cast<double>(m_backgroundNs) / 1e6, 0, 'f', 1)
            : tr("Colors only: this theme has no artwork."));
}

void PlasmaThemePreview::paintEvent(QPaintEvent* event)
{
    QWidget::paintEvent(event);
    if (!m_artwork) {
        return;
    }
    if (m_background.deviceIndependentSize().toSize() != size()
        || m_background.devicePixelRatio() != devicePixelRatio()) {
        buildBackground();
    }
    QPainter(this).drawPixmap(0, 0, m_background);
}

void PlasmaThemePreview::buildBackground()
{
    const QSize pixels = (QSizeF(size()) * devicePixelRatio()).toSize();
    if (m_sample.size() != pixels || m_sample.devicePixelRatio() != devicePixelRatio()) {
        m_sample = QPixmap(pixels);
        m_sample.setDevicePixelRatio(devicePixelRatio());
        QPainter sample(&m_sample);
        paintSampleSpectrum(&sample, size());
    }
    m_background = m_sample;
    QElapsedTimer timer;
    timer.start();
    QPainter painter(&m_background);
    m_artwork->drawPanel(&painter,
                         rect().marginsRemoved({kFrameInset, kFrameInset,
                                                kFrameInset, kFrameInset}),
                         m_sample, m_transparency->value() / 100.0);
    m_backgroundNs = timer.nsecsElapsed();
}

} // namespace AetherSDR
