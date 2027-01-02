#include "TerrainAnalysisWindow.h"

#include "CanonIndicators.h"
#include "CanonMessageBox.h"
#include "CanonScrollBarStyle.h"
#include "FramelessResizer.h"
#include "LightCombo.h"
#include "StageControls.h"
#include "StagePage.h"
#include "TerrainGainView.h"
#include "TerrainInstruments.h"
#include "TerrainSceneView.h"
#include "core/ThemeManager.h"
#include "models/BandDefs.h"

#include <QAccessible>
#include <QButtonGroup>
#include <QCheckBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kMetersPerFoot = 0.3048;
constexpr int kMaxKept = 4;
constexpr double kLowestMhz = 1.8;
constexpr double kHighestMhz = 54.0;
constexpr double kMaxVerticalFt = 350.0;
// Fewer than this on the ground, and how they lie matters.
constexpr int kFewRadials = 8;

struct Soil {
    const char* name;
    double conductivity;
    double permittivity;
};
constexpr Soil kSoils[] = {
    {QT_TRANSLATE_NOOP("AetherSDR::TerrainAnalysisWindow", "Average"), 0.005, 13.0},
    {QT_TRANSLATE_NOOP("AetherSDR::TerrainAnalysisWindow", "Very good (rich soil)"), 0.0303, 20.0},
    {QT_TRANSLATE_NOOP("AetherSDR::TerrainAnalysisWindow", "Poor (rocky)"), 0.002, 13.0},
    {QT_TRANSLATE_NOOP("AetherSDR::TerrainAnalysisWindow", "Very poor (city)"), 0.001, 5.0},
    {QT_TRANSLATE_NOOP("AetherSDR::TerrainAnalysisWindow", "Fresh water"), 0.001, 80.0},
    {QT_TRANSLATE_NOOP("AetherSDR::TerrainAnalysisWindow", "Salt water"), 5.0, 81.0},
};
constexpr int kCustomSoil = -1;

struct KeptStyle {
    const char* token;
    QList<qreal> dashes;
};
const KeptStyle& keptStyle(qsizetype index)
{
    static const KeptStyle styles[kMaxKept] = {
        {"color.canon.category.amber", {10.0, 3.0}},
        {"color.canon.category.violet", {6.0, 2.0, 1.0, 2.0}},
        {"color.canon.category.rose", {1.5, 1.5}},
        {"color.canon.category.teal", {6.0, 2.0, 1.0, 2.0, 1.0, 2.0}},
    };
    return styles[index];
}

// "38.8977, -77.0365". With a semicolon between them, commas are decimal marks.
std::optional<TerrainAnalysisModel::Position> parsePosition(const QString& text)
{
    QString plain = text;
    const bool semicolon = plain.contains(QLatin1Char(';'));
    if (semicolon) {
        plain.replace(QLatin1Char(','), QLatin1Char('.'));
    }
    const QStringList parts =
        plain.split(semicolon ? QLatin1Char(';') : QLatin1Char(','));
    if (parts.size() != 2) {
        return std::nullopt;
    }
    bool latitudeOk = false;
    bool longitudeOk = false;
    const TerrainAnalysisModel::Position position{parts[0].trimmed().toDouble(&latitudeOk),
                                                  parts[1].trimmed().toDouble(&longitudeOk)};
    if (!latitudeOk || !longitudeOk || !(std::abs(position.latitude) <= 90.0)
        || !(std::abs(position.longitude) <= 180.0)) {
        return std::nullopt;
    }
    return position;
}

QString decimal(double value, int places)
{
    return QString::number(value, 'f', places);
}

// Without the zeros a whole number would end in.
QString shortest(double value, int places)
{
    return QString::number(std::round(value * std::pow(10.0, places)) / std::pow(10.0, places), 'g', 8);
}

QLabel* words(const QString& text, const char* tone)
{
    auto* label = new QLabel(text);
    label->setProperty("tone", tone);
    label->setWordWrap(true);
    return label;
}

QPushButton* key(const QString& text, const QString& id, const QString& what = {})
{
    auto* button = new QPushButton(text);
    button->setObjectName(id);
    button->setAccessibleDescription(what);
    button->setToolTip(what);
    styleToggle(button);
    return button;
}

// A knob that reads and writes numbers with a decimal point whatever the
// system's region, as the pictures and files have.
LightKnob* knob(const QString& label, const QString& id, const QString& name, float low, float high,
                ClientCompKnob::ValueMap fromNorm, ClientCompKnob::ValueMap toNorm)
{
    auto* k = new LightKnob(label);
    k->setObjectName(id);
    k->setAccessibleLabel(name);
    k->setLocale(QLocale::c());
    k->setRange(low, high);
    k->setValueFromNorm(std::move(fromNorm));
    k->setNormFromValue(std::move(toNorm));
    return k;
}

// Where the terrain comes from: a tab, with a lamp while it is the one in use.
class SourceTab final : public QPushButton {
public:
    using QPushButton::QPushButton;

    void setInUse(bool inUse)
    {
        m_inUse = inUse;
        setAccessibleDescription(inUse ? tr("In use") : QString());
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QPushButton::paintEvent(event);
        const Palette c = paletteFor(this);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QPointF at(width() - 15.0, height() / 2.0);
        if (m_inUse) {
            QRadialGradient glow(at, 10.0);
            glow.setColorAt(0.0, withAlpha(c.bright, 0.7));
            glow.setColorAt(1.0, withAlpha(c.bright, 0.0));
            p.setPen(Qt::NoPen);
            p.setBrush(glow);
            p.drawEllipse(at, 10.0, 10.0);
        }
        p.setPen(QPen(m_inUse ? c.bright : c.lineHi, 1.2));
        p.setBrush(m_inUse ? QBrush(c.hot) : QBrush(Qt::NoBrush));
        p.drawEllipse(at, 3.4, 3.4);
    }

private:
    bool m_inUse{false};
};

QString windowSheet()
{
    return canonBodyStyleSheet()
        + QStringLiteral(
              "QLabel { font-size: 11px; color: {{color.canon.inkSoft}}; }"
              "QLabel[tone=\"caption\"] { font-size: 10px; font-weight: 600; }"
              "QLabel[tone=\"note\"] { font-size: 10px; color: {{color.canon.muted}}; }"
              "QLabel[tone=\"warning\"] { color: {{color.meter.gainReduction}}; font-weight: 600; }"
              "QLabel#terrainReadout { color: {{color.canon.ink}}; font-weight: 600; }"
              "QCheckBox { font-size: 11px; color: {{color.canon.ink}}; spacing: 7px; }"
              "QCheckBox:focus { color: {{color.canon.cyan}}; }"
              "QLineEdit#terrainPosition { background: {{color.canon.nested}}; color: {{color.canon.ink}};"
              " border: 1px solid {{color.canon.lineHi}}; border-radius: 6px; padding: 4px 8px;"
              " font-size: 12px; selection-background-color: {{color.canon.cyan}};"
              " selection-color: {{color.canon.onAccent}}; }"
              "QLineEdit#terrainPosition:focus { border-color: {{color.canon.cyan}}; }"
              "QPushButton[part=\"source\"] { text-align: left; background: transparent;"
              " color: {{color.canon.inkSoft}}; border: 1px solid transparent; border-radius: 6px;"
              " padding: 6px 26px 6px 12px; font-size: 13px; }"
              "QPushButton[part=\"source\"]:hover { color: {{color.canon.ink}};"
              " border-color: {{color.canon.lineHi}}; }"
              "QPushButton[part=\"source\"]:checked { background: {{color.canon.tabOn|color.canon.control}};"
              " color: {{color.canon.keyOnInk|color.canon.cyan}}; border-color: {{color.canon.cyan}}; }"
              "QPushButton[part=\"source\"]:focus { border: 2px solid {{color.canon.ink}};"
              " padding: 5px 25px 5px 11px; }")
        + canonIndicatorRules() + canonScrollBarRules();
}

} // namespace

TerrainAnalysisWindow::TerrainAnalysisWindow(RadioModel* radio, QWidget* parent)
    : CanonWindow(tr("Terrain Analysis"), parent, Kind::Workspace)
    , m_model(new TerrainAnalysisModel(radio, this))
    , m_metric(m_model->metric())
{
    setObjectName(QStringLiteral("terrainAnalysisWindow"));
    theme::setContainer(this, QStringLiteral("canon/terrainAnalysis"));
    setGeometryStore(&TerrainAnalysisModel::windowGeometry,
                     &TerrainAnalysisModel::setWindowGeometry);
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), windowSheet);

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);
    root->addWidget(makeCanonHeader(tr("Terrain Analysis (experimental)")));
    auto* columns = new QHBoxLayout;
    columns->setSpacing(14);
    root->addLayout(columns, 1);
    columns->addWidget(makeSourceColumn());

    auto* right = new QVBoxLayout;
    right->setSpacing(6);
    columns->addLayout(right, 1);
    right->addLayout(makeToolbar());

    auto* stage = new QHBoxLayout;
    stage->setSpacing(6);
    m_scene = new TerrainSceneView;
    m_scene->setObjectName(QStringLiteral("terrainScene"));
    m_scene->setAccessibleName(tr("Takeoff over the terrain"));
    m_scene->setToolTip(tr("The antenna's pattern over the ground in front of it. Point at an angle, "
                           "or use the arrow keys, to read its gain. Bright ground is in the "
                           "antenna's sight."));
    stage->addWidget(m_scene, 1);
    m_mast = new TerrainMast;
    m_mast->setObjectName(QStringLiteral("terrainMast"));
    m_mast->setAccessibleName(tr("Antenna heights"));
    m_mast->setToolTip(tr("Drag an antenna to change its height."));
    connect(m_mast, &TerrainMast::heightDragged, this, [this](int id, double feet) {
        setHeight(static_cast<std::size_t>(id - 1), feet);
    });
    stage->addWidget(m_mast);
    right->addLayout(stage, 5);

    m_readout = new QLabel;
    m_readout->setObjectName(QStringLiteral("terrainReadout"));
    m_readout->setWordWrap(true);
    right->addWidget(m_readout);

    m_gain = new TerrainGainView;
    m_gain->setObjectName(QStringLiteral("terrainGainPlot"));
    m_gain->setAccessibleName(tr("Gain by takeoff angle"));
    m_gain->setToolTip(tr("Point at an angle, or use the arrow keys, to read its gain."));
    right->addWidget(m_gain, 3);
    for (TerrainView* view : {static_cast<TerrainView*>(m_scene), static_cast<TerrainView*>(m_gain)}) {
        connect(view, &TerrainView::markerMoved, this, [this](std::size_t angle) {
            m_scene->setMarker(angle);
            m_gain->setMarker(angle);
            showReadout();
        });
    }
    right->addLayout(makeControls());

    // The data's owners are all named with the map controls.
    m_credit = words(tr("%1. All credits are under Elevation map.")
                         .arg(TerrainAnalysisModel::mapAttribution().section(QStringLiteral(". "), 0, 0)),
                     "note");
    m_credit->setObjectName(QStringLiteral("terrainCredit"));
    root->addWidget(m_credit);
    root->addWidget(words(tr(
        "Experimental: results do not match every published HFTA example. The terrain is a slice "
        "in one direction, with no trees, buildings or ground to the sides. Only the forward "
        "direction is traced, which matters for a dipole. The antennas are typical designs: "
        "yours may have another gain. Antennas lower than a tenth of a wavelength are less certain. "
        "The soil is the same all the way, so a vertical near the sea can be much stronger at low "
        "angles, and the ground under the antenna is taken as level. "
        "Angles below 1° are not shown."), "note"));

    // Most results are ready at once: only a wait is worth saying.
    m_wait.setSingleShot(true);
    m_wait.setInterval(250);
    connect(&m_wait, &QTimer::timeout, this, [this] {
        m_waiting = true;
        showPatterns();
    });
    m_turn.setSingleShot(true);
    m_turn.setInterval(60);
    connect(&m_turn, &QTimer::timeout, this, [this] { fetchMap(true); });

    connect(m_model, &TerrainAnalysisModel::terrainChanged, this, [this] {
        m_fetch->setEnabled(true);
        setMapStatus({}, false);
        showSource(m_model->source());
        showTerrain();
    });
    connect(m_model, &TerrainAnalysisModel::patternsChanged, this,
            &TerrainAnalysisWindow::showPatterns);
    connect(m_model, &TerrainAnalysisModel::antennaFileOpened, this,
            &TerrainAnalysisWindow::antennaFileOpened);
    connect(m_model, &TerrainAnalysisModel::radioPositionChanged, this,
            &TerrainAnalysisWindow::syncRadioPosition);
    connect(m_model, &TerrainAnalysisModel::mapFailed, this, [this](TerrainElevationError error) {
        m_fetch->setEnabled(true);
        m_fetchedPosition.clear();  // the compass does not ask again, the button does
        switch (error) {
        case TerrainElevationError::DownloadsOff:
            setMapStatus(tr("This area is not saved on this computer. Turn on \"Allow elevation "
                            "downloads\" to get it."), true);
            break;
        case TerrainElevationError::BadPosition:
            setMapStatus(tr("There is no map data beyond 84° north or south."), true);
            break;
        case TerrainElevationError::Network:
            setMapStatus(tr("The map server could not be reached."), true);
            break;
        case TerrainElevationError::ServerBusy:
            setMapStatus(tr("The map server asked for a pause. Try again in a minute."), true);
            break;
        case TerrainElevationError::BadData:
            setMapStatus(tr("The map has no usable data here."), true);
            break;
        }
    });

    m_loading = false;
    m_otherHeightFt = m_heights[0].feet;
    showUnits();
    syncRadioPosition();
    showSource(m_model->source());
    pushStation();
    showPatterns();
    constexpr std::size_t kTenDegrees = 39;
    static_assert(TerrainPattern::angleDegrees(kTenDegrees) == 10.0);
    m_scene->setMarker(kTenDegrees);
    m_gain->setMarker(kTenDegrees);
    showReadout();

    setMinimumSize(1000, 660);
    resize(1160, 800);
}

// ── Where the terrain comes from ────────────────────────────────────────

QWidget* TerrainAnalysisWindow::makeSourceColumn()
{
    auto* column = new QWidget;
    column->setFixedWidth(236);
    auto* rows = new QVBoxLayout(column);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(4);
    m_pages = new QStackedWidget;
    auto* group = new QButtonGroup(this);
    const auto add = [&](const QString& name, const QString& id, QWidget* page) {
        auto* tab = new SourceTab(name);
        tab->setObjectName(id);
        tab->setProperty("part", "source");
        tab->setCheckable(true);
        group->addButton(tab, m_pages->addWidget(page));
        rows->addWidget(tab);
        return tab;
    };
    const auto page = [](const QList<QWidget*>& parts) {
        auto* w = new QWidget;
        auto* inside = new QVBoxLayout(w);
        inside->setContentsMargins(4, 8, 4, 0);
        inside->setSpacing(10);
        for (QWidget* part : parts) {
            inside->addWidget(part);
        }
        inside->addStretch(1);
        return w;
    };

    // In the order of TerrainAnalysisModel::Source.
    auto* level = add(tr("Level ground"), QStringLiteral("terrainLevel"),
                      page({words(tr("Flat ground in every direction: what the other terrains are "
                                     "compared with."), "plain")}));
    auto* open = key(tr("Open .PRO file..."), QStringLiteral("terrainOpenFile"),
                     tr("Opens a terrain profile made for HFTA."));
    connect(open, &QPushButton::clicked, this, &TerrainAnalysisWindow::openFile);
    add(tr("Terrain file"), QStringLiteral("terrainFile"),
        page({words(tr("A terrain profile in the format HFTA uses."), "plain"), open}));
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(makeMapPage());
    add(tr("Elevation map"), QStringLiteral("terrainMap"), scroll);
    connect(group, &QButtonGroup::idClicked, m_pages, &QStackedWidget::setCurrentIndex);
    connect(level, &QPushButton::clicked, m_model, &TerrainAnalysisModel::useLevelGround);
    m_sources = group;
    rows->addWidget(m_pages, 1);
    return column;
}

QWidget* TerrainAnalysisWindow::makeMapPage()
{
    auto* page = new QWidget;
    auto* rows = new QVBoxLayout(page);
    rows->setContentsMargins(4, 8, 8, 0);
    rows->setSpacing(7);

    auto* compass = new TerrainCompass;
    compass->setObjectName(QStringLiteral("terrainCompass"));
    compass->setToolTip(tr("Turn it to the direction to look at, in degrees from true north."));
    compass->setFixedHeight(158);
    rows->addWidget(compass);
    m_bearing = compass->field();
    m_bearing->setObjectName(QStringLiteral("terrainBearing"));
    m_bearing->setAccessibleName(tr("Bearing"));
    m_bearing->setAccessibleDescription(tr("Degrees from true north, 0 to 359"));
    m_bearing->setToolTip(m_bearing->accessibleDescription());
    // The squares for every direction are already here, so the terrain on show
    // can turn with the bearing. Another position waits for the button.
    connect(m_bearing, &QSpinBox::valueChanged, this, [this] {
        if (m_model->source() == TerrainAnalysisModel::Source::Map
            && m_position->text() == m_fetchedPosition && !m_turn.isActive()) {
            m_turn.start();
        }
    });

    rows->addWidget(words(tr("Antenna position: latitude, longitude"), "caption"));
    m_position = new QLineEdit;
    m_position->setObjectName(QStringLiteral("terrainPosition"));
    m_position->setPlaceholderText(QStringLiteral("38.8977, -77.0365"));
    m_position->setAccessibleName(tr("Antenna position"));
    m_position->setAccessibleDescription(
        tr("The antenna's latitude and longitude in decimal degrees, with a comma between them. "
           "South and west are negative."));
    m_position->setToolTip(m_position->accessibleDescription());
    connect(m_position, &QLineEdit::returnPressed, this, [this] { fetchMap(false); });
    rows->addWidget(m_position);

    m_useRadio = key(tr("Use radio's GPS position"), QStringLiteral("terrainUseRadioPosition"));
    connect(m_useRadio, &QPushButton::clicked, this, [this] {
        if (const auto position = m_model->radioPosition()) {
            m_position->setText(QStringLiteral("%1, %2").arg(decimal(position->latitude, 5),
                                                             decimal(position->longitude, 5)));
        }
    });
    rows->addWidget(m_useRadio);

    m_downloads = new QCheckBox(tr("Allow elevation downloads"));
    m_downloads->setObjectName(QStringLiteral("terrainAllowDownloads"));
    const QString consent =
        tr("A download shows Amazon's map server your internet address and which map square you "
           "asked for, 2.4 to 4.9 km across. It does not show your exact position or the bearing. "
           "AetherSDR does not save your position, but it keeps the squares on this computer. Their "
           "names and dates show which areas you looked at, and when. Delete map data removes them.");
    m_downloads->setAccessibleDescription(consent);
    m_downloads->setChecked(m_model->mapDownloads());
    connect(m_downloads, &QCheckBox::toggled, this, [this](bool on) {
        m_model->setMapDownloads(on);
        if (on) {
            setMapStatus({}, false);
        }
    });
    rows->addWidget(m_downloads);
    rows->addWidget(words(consent, "note"));

    auto* row = new QHBoxLayout;
    row->setSpacing(6);
    m_fetch = key(tr("Get terrain"), QStringLiteral("terrainFetch"));
    connect(m_fetch, &QPushButton::clicked, this, [this] { fetchMap(false); });
    row->addWidget(m_fetch, 1);
    auto* clear = key(tr("Delete map data"), QStringLiteral("terrainClearMaps"),
                      tr("Deletes the map squares kept on this computer. Their names and dates "
                         "show which areas you looked at, and when."));
    connect(clear, &QPushButton::clicked, this, [this] {
        const bool deleted = m_model->clearMapData();
        m_fetch->setEnabled(true);  // deleting ends a download
        setMapStatus(deleted ? tr("The saved map data is deleted.")
                             : tr("Some of the saved map data could not be deleted."), !deleted);
    });
    row->addWidget(clear);
    rows->addLayout(row);

    m_mapStatus = new QLabel;
    m_mapStatus->setObjectName(QStringLiteral("terrainMapStatus"));
    m_mapStatus->setWordWrap(true);
    m_mapStatus->hide();
    rows->addWidget(m_mapStatus);
    m_attribution = words(TerrainAnalysisModel::mapAttribution(), "note");
    m_attribution->setObjectName(QStringLiteral("terrainAttribution"));
    rows->addWidget(m_attribution);
    rows->addStretch(1);
    return page;
}

void TerrainAnalysisWindow::showSource(TerrainAnalysisModel::Source source)
{
    const int page = static_cast<int>(source);
    for (QAbstractButton* tab : m_sources->buttons()) {
        static_cast<SourceTab*>(tab)->setInUse(m_sources->id(tab) == page);
    }
    m_sources->button(page)->setChecked(true);
    m_pages->setCurrentIndex(page);
}

// ── The station ─────────────────────────────────────────────────────────

QLayout* TerrainAnalysisWindow::makeToolbar()
{
    auto* row = new QHBoxLayout;
    row->setSpacing(4);
    for (const BandDef& band : kBands) {
        if (band.lowMhz < kLowestMhz || band.highMhz > kHighestMhz) {
            continue;
        }
        auto* chip = new QPushButton(QString::fromLatin1(band.name));
        chip->setObjectName(QStringLiteral("terrainBand%1").arg(QLatin1String(band.name)));
        chip->setAccessibleName(tr("%1 band").arg(QString::fromLatin1(band.name)));
        chip->setCheckable(true);
        chip->setFixedHeight(24);
        chip->setMinimumWidth(34);
        styleChip(chip);
        connect(chip, &QPushButton::clicked, this, [this, mhz = band.defaultFreqMhz] {
            m_frequency->setValue(static_cast<float>(mhz));
            pushStation();
        });
        m_bands.append({chip, band.lowMhz, band.highMhz});
        row->addWidget(chip);
    }
    row->addStretch(1);
    m_keep = key(tr("Keep curve"), QStringLiteral("terrainKeep"));
    connect(m_keep, &QPushButton::clicked, this, [this] {
        // Not while the picture still shows the inputs before these.
        if (m_model->pattern() && !m_model->isCalculating() && m_kept.size() < kMaxKept) {
            m_kept.append({curveName(), *m_model->pattern()});
            showPatterns();
        }
    });
    row->addWidget(m_keep);
    m_clearKept = key(tr("Clear kept"), QStringLiteral("terrainClearKept"));
    connect(m_clearKept, &QPushButton::clicked, this, [this] {
        m_kept.clear();
        showPatterns();
    });
    row->addWidget(m_clearKept);
    return row;
}

QLayout* TerrainAnalysisWindow::makeControls()
{
    auto* row = new QHBoxLayout;
    row->setSpacing(10);
    const auto choices = [&row](const QString& upper, QWidget* a, const QString& lower, QLayout* b) {
        auto* column = new QVBoxLayout;
        column->setSpacing(3);
        column->addWidget(words(upper, "caption"));
        column->addWidget(a);
        column->addSpacing(4);
        column->addWidget(words(lower, "caption"));
        column->addLayout(b);
        column->addStretch(1);
        row->addLayout(column);
    };

    m_antenna = new LightCombo;
    m_antenna->setObjectName(QStringLiteral("terrainAntenna"));
    m_antenna->setAccessibleName(tr("Antenna type"));
    m_antenna->setAccessibleDescription(
        tr("The antennas are typical designs. For your own, enter its gain or open a NEC file."));
    m_antenna->setToolTip(m_antenna->accessibleDescription());
    const auto add = [this](const QString& name, TerrainAntenna type) {
        m_antenna->addItem(name, static_cast<int>(type));
    };
    add(tr("Dipole"), TerrainAntenna::Dipole);
    add(tr("Inverted V"), TerrainAntenna::InvertedV);
    add(tr("End-fed half wave"), TerrainAntenna::EndFedHalfWave);
    add(tr("Off-center-fed dipole"), TerrainAntenna::OffCenterFed);
    add(tr("Horizontal loop"), TerrainAntenna::HorizontalLoop);
    add(tr("2-element Yagi"), TerrainAntenna::Yagi2);
    add(tr("3-element Yagi"), TerrainAntenna::Yagi3);
    add(tr("4-element Yagi"), TerrainAntenna::Yagi4);
    add(tr("5-element Yagi"), TerrainAntenna::Yagi5);
    add(tr("6-element Yagi"), TerrainAntenna::Yagi6);
    add(tr("8-element Yagi"), TerrainAntenna::Yagi8);
    add(tr("Hexbeam"), TerrainAntenna::Hexbeam);
    add(tr("Moxon"), TerrainAntenna::Moxon);
    add(tr("2-element quad"), TerrainAntenna::Quad2);
    add(tr("Trap tribander"), TerrainAntenna::Tribander);
    add(tr("Ground vertical"), TerrainAntenna::VerticalOnGround);
    add(tr("Raised vertical"), TerrainAntenna::VerticalRaised);
    add(tr("Vertical dipole"), TerrainAntenna::VerticalDipole);
    add(tr("My own, by gain"), TerrainAntenna::OwnGain);
    add(tr("My own, NEC file"), TerrainAntenna::OwnModel);
    connect(m_antenna, &QComboBox::currentIndexChanged, this, &TerrainAnalysisWindow::pushStation);

    m_method = new LightCombo;
    m_method->setObjectName(QStringLiteral("terrainMethod"));
    m_method->setAccessibleName(tr("Calculation method"));
    m_method->addItem(tr("Full wave"), static_cast<int>(TerrainModel::FullWave));
    m_method->addItem(tr("Rays"), static_cast<int>(TerrainModel::LossyGround));
    connect(m_method, &QComboBox::currentIndexChanged, this, &TerrainAnalysisWindow::pushStation);
    auto* method = new QHBoxLayout;
    method->addWidget(m_method);
    choices(tr("Antenna"), m_antenna, tr("Method"), method);

    auto* knobs = new QGridLayout;
    knobs->setHorizontalSpacing(4);
    knobs->setVerticalSpacing(4);
    knobs->setRowMinimumHeight(1, 20);  // so nothing moves when Reversed goes
    row->addLayout(knobs, 1);
    int column = 0;
    const auto place = [knobs, &column](LightKnob* k, QWidget* under = nullptr) {
        k->setToolTip(k->accessibleName());
        knobs->addWidget(k, 0, column);
        knobs->setColumnMinimumWidth(column, 62);
        if (under) {
            under->setMinimumWidth(0);
            under->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
            knobs->addWidget(under, 1, column);
        }
        knobs->setColumnStretch(column++, 1);
    };

    // Even steps of pitch, not of MHz: the bands lie that way.
    static const float kOctaves = static_cast<float>(std::log(kHighestMhz / kLowestMhz));
    m_frequency = knob(tr("MHz"), QStringLiteral("terrainFrequency"), tr("Frequency in MHz"),
                       static_cast<float>(kLowestMhz), static_cast<float>(kHighestMhz),
                       [](float n) { return std::round(20.0f * static_cast<float>(kLowestMhz) * std::exp(n * kOctaves)) / 20.0f; },
                       [](float v) { return std::log(v / static_cast<float>(kLowestMhz)) / kOctaves; });
    m_frequency->setPhysicalStep(0.1f);
    m_frequency->setLabelFormat([](float v) { return decimal(v, 3); });
    m_frequency->setValue(14.2f);
    m_frequency->setDefault(14.2f);
    connect(m_frequency, &ClientCompKnob::valueChanged, this, &TerrainAnalysisWindow::pushStation);
    place(m_frequency);

    for (std::size_t i = 0; i < m_heights.size(); ++i) {
        Height& height = m_heights[i];
        const int number = static_cast<int>(i) + 1;
        height.feet = i > 0 ? 0.0 : m_metric ? 15.0 / kMetersPerFoot : 50.0;
        makeFeetKnob(height, tr("Height %1").arg(number), QStringLiteral("terrainHeight%1").arg(number),
                     tr("Antenna %1 height above ground").arg(number), kTerrainMaxElementFt,
                     i > 0 ? tr("None") : QString(), [this, i](double feet) { setHeight(i, feet); });
        if (i == 0) {
            place(height.knob);  // phase is relative to this one
            continue;
        }
        height.reversed = new QPushButton(tr("Reversed"));
        height.reversed->setObjectName(QStringLiteral("terrainReversed%1").arg(number));
        height.reversed->setAccessibleName(tr("Antenna %1 out of phase").arg(number));
        height.reversed->setCheckable(true);
        height.reversed->setFixedHeight(20);
        styleChip(height.reversed, QStringLiteral("color.meter.gainReduction"));
        connect(height.reversed, &QPushButton::toggled, this, &TerrainAnalysisWindow::pushStation);
        place(height.knob, height.reversed);
    }

    // Only one kind of these shows at a time: see showAntennaSettings().
    const auto cell = [](QLabel* caption, QWidget* field) {
        auto* box = new QWidget;
        auto* rows = new QVBoxLayout(box);
        rows->setContentsMargins(0, 0, 0, 0);
        rows->setSpacing(4);
        rows->addStretch(1);
        caption->setWordWrap(false);
        caption->setAlignment(Qt::AlignHCenter);
        caption->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        rows->addWidget(caption);
        field->setMinimumWidth(0);
        field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        rows->addWidget(field);
        rows->addStretch(1);
        return box;
    };
    constexpr int kSecond = 2;  // the columns of Height 2 and Height 3
    constexpr int kThird = 3;

    m_cutFor = new LightCombo;
    m_cutFor->setObjectName(QStringLiteral("terrainCutFor"));
    m_cutFor->setAccessibleName(tr("Band the wire is cut for"));
    m_cutFor->setAccessibleDescription(
        tr("The wire keeps the length it needs on this band, and is used on the band chosen above."));
    m_cutFor->setToolTip(m_cutFor->accessibleDescription());
    m_cutFor->addItem(tr("This one"), 0.0);
    for (const BandDef& band : kBands) {
        if (band.lowMhz >= kLowestMhz && band.highMhz <= kHighestMhz) {
            m_cutFor->addItem(QString::fromLatin1(band.name), band.defaultFreqMhz);
        }
    }
    connect(m_cutFor, &QComboBox::currentIndexChanged, this, &TerrainAnalysisWindow::pushStation);
    m_cutForCell = cell(words(tr("Cut for"), "caption"), m_cutFor);
    knobs->addWidget(m_cutForCell, 0, kSecond);

    m_turned = knob(tr("Turned"), QStringLiteral("terrainTurned"),
                    tr("Degrees the antenna is turned away from the terrain"), -180.0f, 180.0f,
                    [](float n) { return std::round(360.0f * n) - 180.0f; },
                    [](float v) { return (v + 180.0f) / 360.0f; });
    m_turned->setPhysicalStep(1.0f);
    m_turned->setLabelFormat([](float v) { return tr("%1°").arg(shortest(v, 0)); });
    m_turned->setValue(0.0f);
    m_turned->setDefault(0.0f);
    m_turned->setToolTip(tr("How far the antenna is turned away from the direction you look in, as "
                            "on a compass. At 0 a wire runs across it. A file's x axis points there."));
    knobs->addWidget(m_turned, 0, kThird);

    makeFeetKnob(m_length, tr("Length"), QStringLiteral("terrainLength"),
                 tr("Length of the vertical"), kMaxVerticalFt, tr("1/4 wave"),
                 [this](double feet) { setLength(feet); });
    knobs->addWidget(m_length.knob, 0, kSecond);

    m_radials = knob(tr("Radials"), QStringLiteral("terrainRadials"), tr("Number of radials"),
                     static_cast<float>(kTerrainMinRadials), static_cast<float>(kTerrainMaxRadials),
                     [](float n) { return std::round(static_cast<float>(kTerrainMinRadials) * std::pow(static_cast<float>(kTerrainMaxRadials) / kTerrainMinRadials, n)); },
                     [](float v) { return std::log(v / kTerrainMinRadials) / std::log(static_cast<float>(kTerrainMaxRadials) / kTerrainMinRadials); });
    m_radials->setPhysicalStep(1.0f);
    m_radials->setLabelFormat([](float v) { return decimal(v, 0); });
    m_radials->setValue(static_cast<float>(TerrainAntennaOptions{}.radials));
    m_radials->setDefault(static_cast<float>(TerrainAntennaOptions{}.radials));
    m_radials->setToolTip(tr("Radials on the ground, each a quarter wavelength long."));
    knobs->addWidget(m_radials, 0, kThird);

    m_ownGain = knob(tr("Gain"), QStringLiteral("terrainOwnGain"),
                     tr("Gain in free space, in dBi"), static_cast<float>(kTerrainMinGainDbi),
                     static_cast<float>(kTerrainMaxGainDbi),
                     [](float n) { return std::round(400.0f * n) / 10.0f - 20.0f; },
                     [](float v) { return (v + 20.0f) / 40.0f; });
    m_ownGain->setPhysicalStep(0.1f);
    m_ownGain->setLabelFormat([](float v) { return tr("%1 dBi").arg(decimal(v, 1)); });
    m_ownGain->setValue(static_cast<float>(TerrainAntennaOptions{}.gainDbi));
    m_ownGain->setDefault(static_cast<float>(TerrainAntennaOptions{}.gainDbi));
    m_ownGain->setToolTip(tr("Your antenna's gain in free space, in dBi. If you have it in dBd, add "
                             "2.15. It is treated as a horizontal beam or dipole."));
    knobs->addWidget(m_ownGain, 0, kSecond);
    for (LightKnob* k : {m_turned, m_radials, m_ownGain}) {
        k->setAccessibleDescription(k->toolTip() + QLatin1Char(' ') + k->accessibleDescription());
        connect(k, &ClientCompKnob::valueChanged, this, &TerrainAnalysisWindow::pushStation);
    }

    m_antennaFile = key(tr("Open..."), QStringLiteral("terrainOpenAntenna"));
    m_antennaFile->setAccessibleName(tr("Open NEC file"));
    connect(m_antennaFile, &QPushButton::clicked, this, &TerrainAnalysisWindow::openAntennaFile);
    m_antennaFileCaption = words(tr("NEC file"), "caption");
    m_antennaFileCaption->setTextFormat(Qt::PlainText);
    m_antennaFileCaption->setObjectName(QStringLiteral("terrainAntennaFileName"));
    m_antennaFileCell = cell(m_antennaFileCaption, m_antennaFile);
    knobs->addWidget(m_antennaFileCell, 0, kSecond);

    m_conductivity = knob(tr("Conduct."), QStringLiteral("terrainConductivity"), tr("Conductivity in siemens per meter"),
                          0.0f, 100.0f,
                          [](float n) { return n <= 0.0f ? 0.0f : std::pow(10.0f, 6.0f * n - 4.0f); },
                          [](float v) { return v <= 1e-4f ? 0.0f : (std::log10(v) + 4.0f) / 6.0f; });
    m_conductivity->setLabelFormat([](float v) { return QString::number(v, 'g', 3); });
    m_conductivity->setValue(static_cast<float>(kSoils[0].conductivity));
    m_conductivity->setDefault(static_cast<float>(kSoils[0].conductivity));
    place(m_conductivity);
    m_permittivity = knob(tr("Dielectric"), QStringLiteral("terrainPermittivity"),
                          tr("Dielectric constant"), static_cast<float>(kTerrainMinPermittivity),
                          static_cast<float>(kTerrainMaxPermittivity), {}, {});
    m_permittivity->setPhysicalStep(1.0f);
    m_permittivity->setLabelFormat([](float v) { return shortest(v, 1); });
    m_permittivity->setValue(static_cast<float>(kSoils[0].permittivity));
    m_permittivity->setDefault(static_cast<float>(kSoils[0].permittivity));
    place(m_permittivity);
    for (LightKnob* k : {m_conductivity, m_permittivity}) {
        connect(k, &ClientCompKnob::valueChanged, this, &TerrainAnalysisWindow::pushStation);
    }

    m_soil = new LightCombo;
    m_soil->setObjectName(QStringLiteral("terrainSoil"));
    m_soil->setAccessibleName(tr("Soil"));
    for (int i = 0; i < static_cast<int>(std::size(kSoils)); ++i) {
        m_soil->addItem(tr(kSoils[i].name), i);
    }
    m_soil->addItem(tr("Custom"), kCustomSoil);
    connect(m_soil, &QComboBox::currentIndexChanged, this, [this] {
        const int index = m_soil->currentData().toInt();
        if (index != kCustomSoil) {
            m_conductivity->setValue(static_cast<float>(kSoils[index].conductivity));
            m_permittivity->setValue(static_cast<float>(kSoils[index].permittivity));
            pushStation();
        }
    });
    auto* units = new QHBoxLayout;
    units->setSpacing(4);
    auto* pair = new QButtonGroup(this);
    const auto unit = [&](const QString& name, const QString& id, const QString& spoken, bool metric) {
        QPushButton* button = key(name, id);
        button->setAccessibleName(spoken);
        button->setCheckable(true);
        button->setChecked(m_metric == metric);
        pair->addButton(button);
        units->addWidget(button, 1);
        connect(button, &QPushButton::clicked, this, [this, metric] { setMetric(metric); });
    };
    unit(tr("Feet"), QStringLiteral("terrainFeet"), tr("Units: feet"), false);
    unit(tr("Meters"), QStringLiteral("terrainMeters"), tr("Units: meters"), true);
    choices(tr("Soil"), m_soil, tr("Units"), units);
    return row;
}

void TerrainAnalysisWindow::openFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open Terrain Profile"), {},
        tr("Terrain profiles (*.pro *.PRO);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    const auto complain = [this](const QString& text) {
        this->complain(tr("Open Terrain Profile"), text);
    };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        complain(tr("The file could not be opened: %1").arg(file.errorString()));
        return;
    }
    // One byte over the limit is enough for the reader to refuse it.
    const QByteArray data = file.read(kTerrainProfileMaxBytes + 1);
    const QString previousName = m_fileName;
    m_fileName = QFileInfo(path).fileName();

    TerrainProfileResult result = m_model->useFile(data, std::nullopt);
    if (result.error == TerrainProfileError::UnitsMissing) {
        CanonMessageBox box(tr("Terrain Profile Units"),
                            tr("%1 does not say whether it is in feet or meters. Which is it?")
                                .arg(m_fileName), this);
        QPushButton* feet = box.addButton(tr("Feet"), CanonMessageBox::Role::Accept);
        QPushButton* meters = box.addButton(tr("Meters"), CanonMessageBox::Role::Accept);
        box.setDefaultButton(box.addButton(tr("Cancel"), CanonMessageBox::Role::Reject));
        box.exec();
        if (box.clickedButton() != feet && box.clickedButton() != meters) {
            m_fileName = previousName;
            return;
        }
        result = m_model->useFile(data, box.clickedButton() == feet ? TerrainUnits::Feet
                                                                    : TerrainUnits::Meters);
    }
    if (result.error == TerrainProfileError::None) {
        return;
    }
    m_fileName = previousName;
    const auto atLine = [&result](const QString& text) {
        return result.line > 0 ? tr("Line %1: %2").arg(result.line).arg(text) : text;
    };
    switch (result.error) {
    case TerrainProfileError::BadPoints:
        complain(atLine(tr("This is not a usable terrain profile. It needs at least two points. "
                           "The distances must start at 0, and each must be at least 0.1 ft (3 cm) "
                           "beyond the one before.")));
        break;
    case TerrainProfileError::OutOfRange:
        complain(atLine(tr("The profile is too long or too high. It can reach 50,000 ft (15.2 km) "
                           "out and 40,000 ft (12.2 km) up, with 20,000 ft (6.1 km) between its "
                           "lowest and highest.")));
        break;
    case TerrainProfileError::TooLarge:
        complain(tr("The file is too large. A terrain profile can have up to %1 points.")
                     .arg(kTerrainMaxPoints));
        break;
    default:
        complain(atLine(tr("The file holds something other than distances and heights.")));
        break;
    }
}

void TerrainAnalysisWindow::complain(const QString& title, const QString& text)
{
    CanonMessageBox box(title, text, this);
    box.setDefaultButton(box.addButton(tr("OK"), CanonMessageBox::Role::Accept));
    box.exec();
}

void TerrainAnalysisWindow::openAntennaFile()
{
    const QString title = tr("Open NEC File");
    const QString path = QFileDialog::getOpenFileName(
        this, title, {}, tr("NEC antenna models (*.nec *.NEC);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        complain(title, tr("The file could not be opened: %1").arg(file.errorString()));
        return;
    }
    // One byte over the limit is enough for the reader to refuse it.
    m_model->openAntennaFile(file.read(kAntennaFileMaxBytes + 1), QFileInfo(path).fileName());
    showAntennaSettings();
}

void TerrainAnalysisWindow::antennaFileOpened(const AntennaFileResult& result)
{
    if (result.error == AntennaFileError::None) {
        if (!result.overGround) {
            pushStation();
        } else if (m_isFilesHeight) {
            setHeight(0, 0.0);  // it stands at its own height
        } else {
            m_otherHeightFt = 0.0;
            pushStation();
        }
        return;
    }
    showAntennaSettings();
    QString text;
    switch (result.error) {
    case AntennaFileError::None:
        return;
    case AntennaFileError::BadLine:
        text = tr("It cannot be read. This may not be a NEC-2 file.");
        break;
    case AntennaFileError::Unsupported:
        text = tr("%1 is not supported. Only antennas made of wires and fed with a voltage can be "
                  "calculated.").arg(result.card);
        break;
    case AntennaFileError::NoWires:
        text = tr("The file has no wires.");
        break;
    case AntennaFileError::NoSource:
        text = tr("The file does not say where the antenna is fed: it has no EX line.");
        break;
    case AntennaFileError::SourceKind:
        text = tr("It feeds the antenna with a current. With more than one feed, all must be voltages.");
        break;
    case AntennaFileError::TooLarge:
        text = tr("The file is too large for an antenna model.");
        break;
    case AntennaFileError::BadWire:
        text = tr("It does not make a usable wire. Wires need a length, a thickness and at least one "
                  "segment.");
        break;
    case AntennaFileError::TooManySegments:
        text = tr("The antenna has too many segments from here on. It can have %1.")
                   .arg(static_cast<int>(kMaxWireSegments));
        break;
    case AntennaFileError::NoSuchSegment:
        text = tr("It names a wire or a segment that is not in the file.");
        break;
    case AntennaFileError::WiresCross:
        text = tr("Some of the wires cross, overlap or almost touch. Wires can meet only at the ends of "
                  "segments.");
        break;
    case AntennaFileError::TouchesGround:
        text = tr("This wire touches the ground or is under it. All wires must be above it.");
        break;
    case AntennaFileError::TooHigh:
        text = tr("This wire is too far up or down. An antenna can be up to %1 high.")
                   .arg(heightText(kTerrainMaxElementFt * perFoot()));
        break;
    case AntennaFileError::Unsolvable:
        text = tr("The antenna in the file could not be calculated.");
        break;
    }
    complain(tr("Open NEC File"),
             result.line > 0 ? tr("Line %1: %2").arg(result.line).arg(text) : text);
}

void TerrainAnalysisWindow::fetchMap(bool turning)
{
    const auto position = parsePosition(m_position->text());
    if (!position) {
        setMapStatus(tr("Enter the position as latitude, longitude, for example "
                        "38.8977, -77.0365."), true);
        return;
    }
    m_fetchedPosition = m_position->text();
    if (!turning) {
        m_fetch->setEnabled(false);
        setMapStatus(tr("Getting the terrain..."), false);
    }
    m_model->useMap(*position, m_bearing->value());
}

void TerrainAnalysisWindow::setMapStatus(const QString& text, bool warning)
{
    m_mapStatus->setText(text);
    m_mapStatus->setVisible(!text.isEmpty());
    const QString tone = warning ? QStringLiteral("warning") : QString();
    if (m_mapStatus->property("tone").toString() != tone) {
        m_mapStatus->setProperty("tone", tone);
        m_mapStatus->style()->unpolish(m_mapStatus);
        m_mapStatus->style()->polish(m_mapStatus);
    }
    if (!text.isEmpty()) {
        QAccessibleAnnouncementEvent event(m_mapStatus, text);
        QAccessible::updateAccessibility(&event);
    }
}

double TerrainAnalysisWindow::perFoot() const
{
    return m_metric ? kMetersPerFoot : 1.0;
}

QString TerrainAnalysisWindow::heightUnit() const
{
    return m_metric ? tr("m") : tr("ft");
}

QString TerrainAnalysisWindow::heightText(double shown) const
{
    // A height that is there never reads as 0.
    return tr("%1 %2").arg(shown < 0.1 ? QString::number(shown, 'g', 1) : shortest(shown, 2), heightUnit());
}

// A file's antenna can stand at a height of its own; any other is always up.
double TerrainAnalysisWindow::lowestFirst() const
{
    return antenna() == TerrainAntenna::OwnModel ? 0.0 : 1.0;
}

void TerrainAnalysisWindow::setHeight(std::size_t index, double feet)
{
    Height& height = m_heights[index];
    height.feet = std::clamp(feet, index == 0 ? lowestFirst() : 0.0, kTerrainMaxElementFt);
    height.knob->setValue(static_cast<float>(height.feet * perFoot()));
    pushStation();
}

void TerrainAnalysisWindow::setLength(double feet)
{
    m_length.feet = std::clamp(feet, 0.0, kMaxVerticalFt);
    m_length.knob->setValue(static_cast<float>(m_length.feet * perFoot()));
    pushStation();
}

void TerrainAnalysisWindow::makeFeetKnob(Height& height, const QString& label, const QString& id,
                                         const QString& name, double mostFeet, const QString& atZero,
                                         std::function<void(double)> set)
{
    height.mostFeet = mostFeet;
    // Finer near the ground, where most antennas are.
    height.knob = knob(label, id, name, 0.0f, static_cast<float>(mostFeet),
                       [this, mostFeet](float n) { return std::round(static_cast<float>(mostFeet * perFoot()) * n * n * n); },
                       [this, mostFeet](float v) { return std::cbrt(v / static_cast<float>(mostFeet * perFoot())); });
    height.knob->setLabelFormat([this, atZero](float v) {
        return v > 0.0f ? heightText(v) : atZero.isEmpty() ? tr("0 %1").arg(heightUnit()) : atZero;
    });
    height.knob->setPhysicalStep(1.0f);
    height.keys = height.knob->accessibleDescription();
    connect(height.knob, &ClientCompKnob::valueChanged, this, [this, &height, set](float shown) {
        // Leaving the number as it was is not an edit, though it is rounded.
        set(height.feet > 0.0 && shown > 0.0f && heightText(shown) == heightText(height.feet * perFoot())
                ? height.feet : shown / perFoot());
    });
}

void TerrainAnalysisWindow::setMetric(bool metric)
{
    if (m_metric != metric) {
        m_metric = metric;
        m_model->setMetric(metric);
        showUnits();
        showTerrain();
    }
}

void TerrainAnalysisWindow::showUnits()
{
    const auto show = [this](const Height& height, float usual) {
        height.knob->setRange(0.0f, static_cast<float>(height.mostFeet * perFoot()));
        height.knob->setDefault(usual);
        height.knob->setValue(static_cast<float>(height.feet * perFoot()));
    };
    for (std::size_t i = 0; i < m_heights.size(); ++i) {
        show(m_heights[i], i > 0 ? 0.0f : m_metric ? 15.0f : 50.0f);
    }
    show(m_length, 0.0f);
}

TerrainAntenna TerrainAnalysisWindow::antenna() const
{
    return static_cast<TerrainAntenna>(m_antenna->currentData().toInt());
}

bool TerrainAnalysisWindow::takesHeight(std::size_t index) const
{
    return antenna() != TerrainAntenna::VerticalOnGround && (index == 0 || isStackable(antenna()));
}

bool TerrainAnalysisWindow::isUp(std::size_t index) const
{
    return takesHeight(index) && (index == 0 || m_heights[index].feet > 0.0);
}

TerrainAntennaOptions TerrainAnalysisWindow::antennaOptions() const
{
    TerrainAntennaOptions options;
    options.cutForMhz = m_cutFor->currentData().toDouble();
    // The engine turns the other way.
    options.turnedDegrees = isTurnable(antenna()) ? -m_turned->value() : 0.0;
    options.lengthFt = m_length.feet;
    options.radials = static_cast<int>(std::lround(m_radials->value()));
    options.gainDbi = m_ownGain->value();
    return options;
}

void TerrainAnalysisWindow::showAntennaSettings()
{
    const TerrainAntenna type = antenna();
    const bool stacks = isStackable(type);
    const bool oneWire = type >= TerrainAntenna::InvertedV && type <= TerrainAntenna::HorizontalLoop;
    for (Height& height : m_heights) {
        if (height.reversed) {
            height.knob->setVisible(stacks);
            height.reversed->setVisible(stacks);
        }
    }
    m_cutForCell->setVisible(oneWire);
    m_turned->setVisible(isTurnable(type));
    m_length.knob->setVisible(type == TerrainAntenna::VerticalOnGround
                              || type == TerrainAntenna::VerticalRaised);
    m_radials->setVisible(type == TerrainAntenna::VerticalOnGround);
    m_ownGain->setVisible(type == TerrainAntenna::OwnGain);
    m_antennaFileCell->setVisible(type == TerrainAntenna::OwnModel);

    const QString name = m_model->antennaFileName();
    const bool opening = m_model->isOpeningAntennaFile();
    const QString open = opening ? tr("Reading the file...")
        : name.isEmpty() ? tr("Opens an antenna model made with EZNEC, 4nec2 or another NEC-2 program.")
                         : tr("In use: %1. Opens another NEC-2 model.").arg(name);
    m_antennaFile->setEnabled(!opening);
    m_antennaFile->setToolTip(Qt::convertFromPlainText(open));
    m_antennaFile->setAccessibleDescription(open);
    if (!name.isEmpty()) {
        constexpr int kColumn = 76;
        m_antennaFileCaption->setText(m_antennaFileCaption->fontMetrics().elidedText(
            name, Qt::ElideMiddle, std::max(kColumn, m_antennaFileCaption->width())));
        m_antennaFileCaption->setToolTip(Qt::convertFromPlainText(name));
    }
    const QString length = tr("How tall the vertical is, from 1/20 to 5/8 of a wavelength. 0 is a "
                              "quarter wavelength. A short one is tuned with a coil at its foot.");
    m_length.knob->setToolTip(length);
    m_length.knob->setAccessibleDescription(length + QLatin1Char(' ') + m_length.keys);

    QString where;  // on the antenna the height is taken
    switch (type) {
    case TerrainAntenna::InvertedV: where = tr("Height of the middle. The ends hang lower."); break;
    case TerrainAntenna::Quad2: where = tr("Height of the middle of the loops."); break;
    case TerrainAntenna::VerticalOnGround: where = tr("This vertical stands on the ground."); break;
    case TerrainAntenna::VerticalRaised: where = tr("Height of the radials above ground."); break;
    case TerrainAntenna::VerticalDipole: where = tr("Height of the lower end."); break;
    case TerrainAntenna::OwnModel: where = tr("Added to the heights in the file."); break;
    default: break;
    }
    for (std::size_t i = 0; i < m_heights.size(); ++i) {
        const Height& height = m_heights[i];
        height.knob->setEnabled(takesHeight(i));
        height.knob->setToolTip(where.isEmpty() ? height.knob->accessibleName() : where);
        height.knob->setAccessibleDescription(!takesHeight(i) ? where
            : where.isEmpty() ? height.keys : where + QLatin1Char(' ') + height.keys);
    }
}

QString TerrainAnalysisWindow::antennaText() const
{
    QStringList parts{m_antenna->currentText()};
    const auto turned = [&] {
        if (m_turned->value() != 0.0f) {
            parts << tr("turned %1°").arg(shortest(m_turned->value(), 0));
        }
    };
    const auto length = [&] {
        if (m_length.feet > 0.0) {
            const double used
                = terrainVerticalLengthFt(antenna(), antennaOptions(), m_frequency->value());
            parts << tr("%1 tall").arg(heightText(used * perFoot()));
        }
    };
    switch (antenna()) {
    case TerrainAntenna::InvertedV:
    case TerrainAntenna::EndFedHalfWave:
    case TerrainAntenna::OffCenterFed:
    case TerrainAntenna::HorizontalLoop:
        if (m_cutFor->currentData().toDouble() > 0.0) {
            parts << tr("cut for %1").arg(m_cutFor->currentText());
        }
        turned();
        break;
    case TerrainAntenna::VerticalOnGround:
        length();
        parts << tr("%1 radials").arg(antennaOptions().radials);
        break;
    case TerrainAntenna::VerticalRaised:
        length();
        break;
    case TerrainAntenna::OwnGain:
        parts = {tr("Own antenna, %1 dBi").arg(decimal(m_ownGain->value(), 1))};
        break;
    case TerrainAntenna::OwnModel:
        parts = {m_model->antennaFileName()};
        turned();
        break;
    default:
        break;
    }
    return parts.join(QStringLiteral(", "));
}

QString TerrainAnalysisWindow::antennaNote() const
{
    const TerrainAntenna type = antenna();
    QStringList notes;
    if (m_length.feet > 0.0
        && (type == TerrainAntenna::VerticalOnGround || type == TerrainAntenna::VerticalRaised)) {
        const double used = terrainVerticalLengthFt(type, antennaOptions(), m_frequency->value());
        if (std::abs(used - m_length.feet) > 0.01) {
            notes << tr("Calculated as %1 tall: a vertical can be 1/20 to 5/8 of a wavelength.")
                         .arg(heightText(used * perFoot()));
        }
    }
    if (type == TerrainAntenna::VerticalOnGround && antennaOptions().radials < kFewRadials) {
        notes << tr("With so few radials on the ground, the gain can be off by several dB.");
    }
    return notes.join(QLatin1Char(' '));
}

QString TerrainAnalysisWindow::problemText() const
{
    const TerrainAntenna type = antenna();
    if (type == TerrainAntenna::OwnModel) {
        const std::optional<AntennaFileResult>& file = m_model->antennaFile();
        if (!file) {
            return tr("Open a NEC file to see its pattern.");
        }
        if (file->lowestFt + m_heights[0].feet <= 0.0) {
            return tr("Part of the antenna would be in the ground. Set Height 1 above %1.")
                .arg(heightText(-file->lowestFt * perFoot()));
        }
        constexpr double kLightFtMhz = 983.5712;
        return file->longestSegmentFt >= kLongestWireSegment * kLightFtMhz / m_frequency->value()
            ? tr("The segments in the file are too long for this band: they must be shorter than half "
                 "a wavelength.")
            : tr("The antenna in the file could not be calculated on this band.");
    }
    if (!terrainAntennaCovers(type, m_frequency->value())) {
        return tr("The trap tribander is for 20, 15 and 10 m only.");
    }
    return usesWires(type) && type != TerrainAntenna::VerticalOnGround
        ? tr("This antenna could not be calculated. It may be too low: no part of it can touch the "
             "ground.")
        : tr("This terrain could not be calculated.");
}

void TerrainAnalysisWindow::pushStation()
{
    if (m_loading) {
        return;
    }
    if (m_isFilesHeight != (antenna() == TerrainAntenna::OwnModel)) {
        m_isFilesHeight = !m_isFilesHeight;
        setHeight(0, std::exchange(m_otherHeightFt, m_heights[0].feet));
        return;
    }
    showAntennaSettings();
    TerrainAnalysisModel::Station station;
    station.frequencyMhz = std::clamp(static_cast<double>(m_frequency->value()), kLowestMhz, kHighestMhz);
    station.antenna = antenna();
    station.options = antennaOptions();
    station.elements.clear();
    const bool wires = usesWires(station.antenna);
    for (std::size_t i = 0; i < m_heights.size(); ++i) {
        Height& height = m_heights[i];
        const bool up = isUp(i);
        height.knob->setLit(up);
        if (height.reversed) {
            height.reversed->setEnabled(up);
            const QString why = up ? tr("Fed the other way round from antenna 1.")
                                   : tr("Give this antenna a height first.");
            height.reversed->setToolTip(why);
            height.reversed->setAccessibleDescription(why);
        }
        if (up) {
            station.elements.push_back({height.feet, height.isReversed()});
        }
    }
    if (station.antenna == TerrainAntenna::VerticalOnGround) {
        station.elements = {{0.0, false}};
    }
    station.ground = {m_permittivity->value(), m_conductivity->value()};
    if (wires != m_methodBefore.has_value()) {
        const QSignalBlocker block(m_method);
        if (wires) {
            m_methodBefore = m_method->currentIndex();
            m_method->setCurrentIndex(m_method->findData(static_cast<int>(TerrainModel::FullWave)));
        } else {
            m_method->setCurrentIndex(*std::exchange(m_methodBefore, std::nullopt));
        }
    }
    m_method->setEnabled(!wires);
    m_method->setAccessibleDescription(wires
        ? tr("This antenna is calculated by full wave only.")
        : tr("Full wave is the more accurate on most terrain. Rays can be better where the ground "
             "falls away steeply. Where the two differ, trust neither too much."));
    m_method->setToolTip(m_method->accessibleDescription());
    station.method = static_cast<TerrainModel>(m_method->currentData().toInt());

    // The soil's name, if its two numbers have one.
    int soil = kCustomSoil;
    for (int i = 0; i < static_cast<int>(std::size(kSoils)); ++i) {
        if (static_cast<float>(kSoils[i].conductivity) == m_conductivity->value()
            && static_cast<float>(kSoils[i].permittivity) == m_permittivity->value()) {
            soil = i;
        }
    }
    {
        const QSignalBlocker block(m_soil);
        m_soil->setCurrentIndex(m_soil->findData(soil));
    }
    for (const Band& band : m_bands) {
        band.chip->setChecked(station.frequencyMhz >= band.low - 1e-4
                              && station.frequencyMhz <= band.high + 1e-4);
    }
    m_model->setStation(station);
    showTerrain();
}

QString TerrainAnalysisWindow::curveName() const
{
    QStringList heights;
    for (std::size_t i = 0; i < m_heights.size(); ++i) {
        if (isUp(i)) {
            const QString text = shortest(m_heights[i].feet * perFoot(), 2);
            heights << (m_heights[i].isReversed() ? QLatin1Char('-') + text : text);
        }
    }
    if (heights.isEmpty()) {
        return tr("%1 MHz, %2, %3")
            .arg(decimal(m_frequency->value(), 3), antennaText(), m_terrainName);
    }
    return tr("%1 MHz, %2, %3 %4, %5")
        .arg(decimal(m_frequency->value(), 3), antennaText(),
             heights.join(QLatin1Char('/')), heightUnit(), m_terrainName);
}

void TerrainAnalysisWindow::showTerrain()
{
    const std::vector<TerrainPoint>& profile = m_model->profile();
    switch (m_model->source()) {
    case TerrainAnalysisModel::Source::Level:
        m_terrainName = tr("Level ground");
        break;
    case TerrainAnalysisModel::Source::File:
        m_terrainName = m_fileName;
        break;
    case TerrainAnalysisModel::Source::Map:
        m_terrainName = tr("Map, bearing %1°").arg(decimal(m_model->bearing(), 0));
        break;
    }
    const bool fromMap = m_model->source() == TerrainAnalysisModel::Source::Map;
    m_attribution->setVisible(fromMap);
    m_credit->setVisible(fromMap);

    std::vector<double> heights;
    std::vector<TerrainMast::Antenna> antennas;
    for (std::size_t i = 0; i < m_heights.size(); ++i) {
        if (isUp(i)) {
            heights.push_back(m_heights[i].feet);
            antennas.push_back({static_cast<int>(i) + 1, heights.back(), m_heights[i].isReversed()});
        }
    }
    double uprightFt = 0.0;
    if (isVerticalAntenna(antenna())) {
        uprightFt = terrainVerticalLengthFt(antenna(), antennaOptions(), m_frequency->value());
        if (heights.empty()) {
            heights.push_back(0.0);
        }
    }
    m_scene->setTerrain(m_terrainName, profile, heights, uprightFt, m_metric);
    m_mast->setAntennas(antennas, m_metric);
    showReadout();
}

void TerrainAnalysisWindow::showPatterns()
{
    if (!m_model->isCalculating()) {
        m_wait.stop();
        m_waiting = false;
    } else if (!m_waiting && !m_wait.isActive()) {
        m_wait.start();
    }
    const std::optional<TerrainPattern>& pattern = m_model->pattern();
    const std::optional<TerrainPattern>& level = m_model->levelPattern();
    const bool isLevel = m_model->source() == TerrainAnalysisModel::Source::Level;

    QList<TerrainCurve> curves;
    if (pattern) {
        curves.append({isLevel ? tr("Level ground") : tr("This terrain"), *pattern,
                       QStringLiteral("color.canon.aqua"), {}});
        if (level && !isLevel) {
            curves.append({tr("Level ground"), *level, QStringLiteral("color.canon.muted"), {4.0, 3.0}, true});
        }
        for (qsizetype i = 0; i < m_kept.size(); ++i) {
            const KeptStyle& style = keptStyle(i);
            curves.append({tr("%1: %2").arg(i + 1).arg(m_kept[i].name), m_kept[i].pattern,
                           QLatin1String(style.token), style.dashes});
        }
    }
    m_scene->setMessage(m_model->isCalculating() ? tr("Calculating...") : problemText());
    for (TerrainView* view : {static_cast<TerrainView*>(m_scene), static_cast<TerrainView*>(m_gain)}) {
        view->setCurves(curves);
        view->setDimmed(m_waiting);
    }

    const bool full = m_kept.size() >= kMaxKept;
    m_keep->setEnabled(pattern && !m_waiting && !full);
    const QString why = full ? tr("%1 curves are kept. Clear them to keep another.").arg(kMaxKept)
        : !pattern || m_waiting ? tr("There is no finished curve to keep yet.")
                                : tr("Keeps this curve in the pictures while you try other heights, "
                                     "bands or directions.");
    m_keep->setToolTip(why);
    m_keep->setAccessibleDescription(why);
    m_clearKept->setEnabled(!m_kept.isEmpty());
    const QString clear = m_kept.isEmpty() ? tr("No curves are kept.") : tr("Removes the kept curves.");
    m_clearKept->setToolTip(clear);
    m_clearKept->setAccessibleDescription(clear);
    showReadout();
}

void TerrainAnalysisWindow::showReadout()
{
    const std::size_t index = m_gain->marker();
    const std::optional<TerrainPattern>& pattern = m_model->pattern();
    const std::optional<TerrainPattern>& level = m_model->levelPattern();
    if (!pattern || m_waiting) {
        const QString text = m_model->isCalculating() ? tr("Calculating...") : problemText();
        m_readout->setText(text);
        m_scene->setSummary(text);
        m_gain->setSummary(text);
        return;
    }
    const bool isLevel = m_model->source() == TerrainAnalysisModel::Source::Level;
    const auto gain = [index](const TerrainPattern& p) {
        return tr("%1 dBi").arg(decimal(p.gainDbi[index], 1));
    };
    QStringList parts{gain(*pattern)};
    if (level && !isLevel) {
        parts << tr("level ground: %1").arg(gain(*level));
    }
    for (qsizetype i = 0; i < m_kept.size(); ++i) {
        parts << tr("curve %1: %2").arg(i + 1).arg(gain(m_kept[i].pattern));
    }
    QString readout = tr("At %1°: %2").arg(decimal(TerrainPattern::angleDegrees(index), 2),
                                           parts.join(QStringLiteral(", ")));
    if (const QString note = antennaNote(); !note.isEmpty()) {
        readout += QStringLiteral(". ") + note;
    }
    m_readout->setText(readout);

    const auto strongest = [](const TerrainPattern& p) {
        const std::size_t i = strongestTerrainAngle(p);
        return tr("%1 dBi at %2°").arg(decimal(p.gainDbi[i], 1),
                                       decimal(TerrainPattern::angleDegrees(i), 2));
    };
    QString summary = tr("Strongest: %1").arg(strongest(*pattern));
    if (level && !isLevel) {
        summary += tr(" (level ground: %1)").arg(strongest(*level));
    }
    summary += QStringLiteral(". ") + readout;
    m_gain->setSummary(summary);

    const auto [low, high] = std::minmax_element(
        m_model->profile().begin(), m_model->profile().end(),
        [](const TerrainPoint& a, const TerrainPoint& b) { return a.heightFt < b.heightFt; });
    m_scene->setSummary(
        tr("%1. %2 %3 long, from %4 to %5 %3 high, %6 %3 at the antenna. %7")
            .arg(m_terrainName, decimal(m_model->profile().back().distanceFt * perFoot(), 0),
                 heightUnit(), decimal(low->heightFt * perFoot(), 0),
                 decimal(high->heightFt * perFoot(), 0),
                 decimal(m_model->profile().front().heightFt * perFoot(), 0), summary));
}

void TerrainAnalysisWindow::syncRadioPosition()
{
    const bool available = m_model->radioPosition().has_value();
    m_useRadio->setEnabled(available);
    const QString why = available
        ? tr("Fills in the position the radio's GPS reports.")
        : tr("Unavailable: no connected radio reports a GPS position.");
    m_useRadio->setAccessibleDescription(why);
    m_useRadio->setToolTip(why);
}

} // namespace AetherSDR
