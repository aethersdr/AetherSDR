#include "TerrainAnalysisWindow.h"

#include "CanonMessageBox.h"
#include "ComboStyle.h"
#include "FramelessResizer.h"
#include "GeniusSetup.h"
#include "TerrainPlot.h"
#include "core/ThemeManager.h"

#include <QAccessible>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr double kMetersPerFoot = 0.3048;
constexpr int kMaxKept = 4;
// The engine does not model the angles below this one well.
constexpr std::size_t kFirstAngle = 3;
static_assert(TerrainPattern::angleDegrees(kFirstAngle) == 1.0);
constexpr double kGainRangeDb = 35.0;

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
        {"color.canon.category.amber", {6.0, 2.0}},
        {"color.canon.category.violet", {6.0, 2.0, 1.0, 2.0}},
        {"color.canon.category.rose", {1.5, 1.5}},
        {"color.canon.category.teal", {10.0, 2.0, 2.0, 2.0, 2.0, 2.0}},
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

std::size_t strongestAngle(const TerrainPattern& pattern)
{
    return static_cast<std::size_t>(
        std::max_element(pattern.gainDbi.begin() + kFirstAngle, pattern.gainDbi.end())
        - pattern.gainDbi.begin());
}

QPolygonF gainLine(const TerrainPattern& pattern)
{
    QPolygonF line;
    for (std::size_t i = kFirstAngle; i < TerrainPattern::kAngles; ++i) {
        line.append({TerrainPattern::angleDegrees(i), pattern.gainDbi[i]});
    }
    return line;
}

QString decimal(double value, int places)
{
    return QString::number(value, 'f', places);
}

QLabel* note(const QString& text)
{
    auto* label = new QLabel(text);
    label->setProperty("tone", "note");
    label->setWordWrap(true);
    return label;
}

// A decimal point whatever the system's region, as the plots and files have.
QDoubleSpinBox* numberField(const QString& id, const QString& name, double low, double high,
                            int decimals, double step)
{
    auto* spin = new QDoubleSpinBox;
    spin->setObjectName(id);
    spin->setAccessibleName(name);
    spin->setLocale(QLocale::c());
    spin->setDecimals(decimals);
    spin->setRange(low, high);
    spin->setSingleStep(step);
    spin->setKeyboardTracking(false);
    return spin;
}

QFormLayout* formIn(QGroupBox* box)
{
    auto* form = new QFormLayout(box);
    form->setContentsMargins(12, 10, 12, 12);
    form->setSpacing(7);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    return form;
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
    applyCanonSheet(bodyWidget(), [] {
        return GeniusSetup::styleSheet()
            + QStringLiteral(
                  "QLabel, QCheckBox, QPushButton { font-size: 13px; }"
                  "QComboBox, QSpinBox { padding: 4px 8px; font-size: 13px; }"
                  "QDoubleSpinBox { color: {{color.canon.ink}}; background: {{color.canon.control}};"
                  " border: 1px solid {{color.canon.lineHi}}; border-radius: 5px;"
                  " padding: 4px 8px; font-size: 13px; }"
                  "QDoubleSpinBox:focus, QSpinBox:focus, QComboBox:focus {"
                  " border-color: {{color.canon.cyan}}; }"
                  "QLabel[tone=\"note\"] { color: {{color.canon.muted}}; font-size: 11px; }"
                  "QLabel[tone=\"warning\"] { font-size: 12px; }"
                  "QLabel#terrainPeak { color: {{color.canon.ink}}; font-weight: 600; }")
            + QStringLiteral("QComboBox::drop-down { border: none; width: 20px; }")
            + comboArrowRule() + canonSpinArrowRules();
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(10);
    root->addWidget(makeCanonHeader(tr("Terrain Analysis (experimental)")));
    auto* columns = new QHBoxLayout;
    columns->setSpacing(14);
    root->addLayout(columns, 1);

    auto* controls = new QWidget;
    auto* left = new QVBoxLayout(controls);
    left->setContentsMargins(0, 0, 8, 0);
    left->setSpacing(6);
    left->addWidget(makeTerrainGroup());
    left->addWidget(makeMapGroup());
    left->addWidget(makeAntennaGroup());
    left->addWidget(makeGroundGroup());
    m_attribution = note(TerrainAnalysisModel::mapAttribution());
    m_attribution->setObjectName(QStringLiteral("terrainAttribution"));
    left->addWidget(m_attribution);
    left->addStretch(1);
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(controls);
    scroll->setFixedWidth(372);
    columns->addWidget(scroll);

    auto* right = new QVBoxLayout;
    right->setSpacing(6);
    columns->addLayout(right, 1);

    m_gainPlot = new TerrainPlot(tr("Gain by takeoff angle"));
    m_gainPlot->setObjectName(QStringLiteral("terrainGainPlot"));
    m_gainPlot->setToolTip(tr("Point at an angle, or use the arrow keys, to read its gain."));
    m_gainPlot->enableMarker(TerrainPattern::kStepDegrees,
                             TerrainPattern::angleDegrees(kFirstAngle));
    connect(m_gainPlot, &TerrainPlot::markerMoved, this, &TerrainAnalysisWindow::showReadout);
    right->addWidget(m_gainPlot, 3);

    m_peak = new QLabel;
    m_peak->setObjectName(QStringLiteral("terrainPeak"));
    m_peak->setWordWrap(true);
    right->addWidget(m_peak);
    auto* readoutRow = new QHBoxLayout;
    m_readout = new QLabel;
    m_readout->setObjectName(QStringLiteral("terrainReadout"));
    m_readout->setWordWrap(true);
    readoutRow->addWidget(m_readout, 1);
    m_keep = new QPushButton(tr("Keep curve"));
    m_keep->setObjectName(QStringLiteral("terrainKeep"));
    connect(m_keep, &QPushButton::clicked, this, [this] {
        if (m_model->pattern() && m_kept.size() < kMaxKept) {
            m_kept.append({curveName(), *m_model->pattern()});
            showPatterns();
        }
    });
    readoutRow->addWidget(m_keep);
    m_clearKept = new QPushButton(tr("Clear kept"));
    m_clearKept->setObjectName(QStringLiteral("terrainClearKept"));
    connect(m_clearKept, &QPushButton::clicked, this, [this] {
        m_kept.clear();
        showPatterns();
    });
    readoutRow->addWidget(m_clearKept);
    right->addLayout(readoutRow);

    m_profilePlot = new TerrainPlot(tr("Terrain profile"));
    m_profilePlot->setObjectName(QStringLiteral("terrainProfilePlot"));
    right->addWidget(m_profilePlot, 2);
    // The data's owners are all named below the controls.
    m_credit = note(tr("%1. All credits are below the controls on the left.")
                        .arg(TerrainAnalysisModel::mapAttribution().section(QStringLiteral(". "), 0, 0)));
    m_credit->setObjectName(QStringLiteral("terrainCredit"));
    right->addWidget(m_credit);

    right->addWidget(note(tr(
        "Experimental: results do not match every published HFTA example. The terrain is a slice "
        "in one direction, with no trees, buildings or ground to the sides. Only the forward "
        "direction is traced, which matters for a dipole. Stacked antennas are treated as not "
        "affecting each other, which overstates the gain of close spacings. An antenna's own gain "
        "is fixed, also when it is low. Angles below 1° are not shown.")));

    connect(m_model, &TerrainAnalysisModel::terrainChanged, this, [this] {
        m_fetch->setEnabled(true);
        setMapStatus({}, false);
        showTerrain();
    });
    connect(m_model, &TerrainAnalysisModel::patternsChanged, this,
            &TerrainAnalysisWindow::showPatterns);
    connect(m_model, &TerrainAnalysisModel::radioPositionChanged, this,
            &TerrainAnalysisWindow::syncRadioPosition);
    connect(m_model, &TerrainAnalysisModel::mapFailed, this, [this](TerrainElevationError error) {
        m_fetch->setEnabled(true);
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

    ModemChrome::insetSpinText(bodyWidget(), 7);

    m_loading = false;
    showUnits();
    syncRadioPosition();
    pushStation();
    showTerrain();
    showPatterns();
    m_gainPlot->setMarker(10.0);

    setMinimumSize(940, 600);
    resize(1120, 780);
}

QGroupBox* TerrainAnalysisWindow::makeTerrainGroup()
{
    auto* box = new QGroupBox(tr("Terrain"));
    auto* column = new QVBoxLayout(box);
    column->setContentsMargins(12, 10, 12, 12);
    m_terrainName = new QLabel;
    m_terrainName->setObjectName(QStringLiteral("terrainName"));
    m_terrainName->setWordWrap(true);
    column->addWidget(m_terrainName);
    auto* row = new QHBoxLayout;
    auto* level = new QPushButton(tr("Level ground"));
    level->setObjectName(QStringLiteral("terrainLevel"));
    connect(level, &QPushButton::clicked, m_model, &TerrainAnalysisModel::useLevelGround);
    row->addWidget(level);
    auto* open = new QPushButton(tr("Open .PRO file..."));
    open->setObjectName(QStringLiteral("terrainOpenFile"));
    open->setAccessibleDescription(tr("Opens a terrain profile made for HFTA."));
    open->setToolTip(open->accessibleDescription());
    connect(open, &QPushButton::clicked, this, &TerrainAnalysisWindow::openFile);
    row->addWidget(open, 1);
    column->addLayout(row);
    return box;
}

QGroupBox* TerrainAnalysisWindow::makeMapGroup()
{
    auto* box = new QGroupBox(tr("Terrain from elevation maps"));
    auto* form = formIn(box);

    m_position = new QLineEdit;
    m_position->setObjectName(QStringLiteral("terrainPosition"));
    m_position->setPlaceholderText(QStringLiteral("38.8977, -77.0365"));
    m_position->setAccessibleDescription(
        tr("The antenna's latitude and longitude in decimal degrees, with a comma between them. "
           "South and west are negative."));
    m_position->setToolTip(m_position->accessibleDescription());
    connect(m_position, &QLineEdit::returnPressed, this, &TerrainAnalysisWindow::fetchMap);
    form->addRow(tr("Lat, lon:"), m_position);
    m_position->setAccessibleName(tr("Antenna position"));

    m_useRadio = new QPushButton(tr("Use radio's GPS position"));
    m_useRadio->setObjectName(QStringLiteral("terrainUseRadioPosition"));
    connect(m_useRadio, &QPushButton::clicked, this, [this] {
        if (const auto position = m_model->radioPosition()) {
            m_position->setText(QStringLiteral("%1, %2").arg(decimal(position->latitude, 5),
                                                             decimal(position->longitude, 5)));
        }
    });
    form->addRow(m_useRadio);

    m_bearing = new QSpinBox;
    m_bearing->setObjectName(QStringLiteral("terrainBearing"));
    m_bearing->setRange(0, 359);
    m_bearing->setWrapping(true);
    m_bearing->setSuffix(QStringLiteral("°"));
    m_bearing->setKeyboardTracking(false);
    m_bearing->setAccessibleName(tr("Bearing"));
    m_bearing->setAccessibleDescription(tr("Degrees from true north, 0 to 359"));
    m_bearing->setToolTip(m_bearing->accessibleDescription());
    // The squares for every direction are already here, so the terrain on show
    // can turn with the bearing. Another position waits for the button.
    connect(m_bearing, &QSpinBox::valueChanged, this, [this] {
        if (m_model->source() == TerrainAnalysisModel::Source::Map
            && m_position->text() == m_fetchedPosition) {
            fetchMap();
        }
    });
    form->addRow(tr("Bearing:"), m_bearing);

    m_downloads = new QCheckBox(tr("Allow elevation downloads"));
    m_downloads->setObjectName(QStringLiteral("terrainAllowDownloads"));
    const QString consent =
        tr("A download shows Amazon's map server your internet address and which map square you "
           "asked for, 2.4 to 4.9 km across. It does not show your exact position or the bearing. "
           "AetherSDR does not save your position.");
    m_downloads->setAccessibleDescription(consent);
    m_downloads->setChecked(m_model->mapDownloads());
    connect(m_downloads, &QCheckBox::toggled, this, [this](bool on) {
        m_model->setMapDownloads(on);
        if (on) {
            setMapStatus({}, false);
        }
    });
    form->addRow(m_downloads);
    form->addRow(note(consent));

    auto* row = new QHBoxLayout;
    m_fetch = new QPushButton(tr("Get terrain"));
    m_fetch->setObjectName(QStringLiteral("terrainFetch"));
    connect(m_fetch, &QPushButton::clicked, this, &TerrainAnalysisWindow::fetchMap);
    row->addWidget(m_fetch, 1);
    auto* clear = new QPushButton(tr("Delete map data"));
    clear->setObjectName(QStringLiteral("terrainClearMaps"));
    clear->setAccessibleDescription(
        tr("Deletes the map squares kept on this computer. Their names show which areas you "
           "looked at."));
    clear->setToolTip(clear->accessibleDescription());
    connect(clear, &QPushButton::clicked, this, [this] {
        const bool deleted = m_model->clearMapData();
        setMapStatus(deleted ? tr("The saved map data is deleted.")
                             : tr("Some of the saved map data could not be deleted."), !deleted);
    });
    row->addWidget(clear);
    form->addRow(row);

    m_mapStatus = new QLabel;
    m_mapStatus->setObjectName(QStringLiteral("terrainMapStatus"));
    m_mapStatus->setWordWrap(true);
    m_mapStatus->hide();
    form->addRow(m_mapStatus);
    return box;
}

QGroupBox* TerrainAnalysisWindow::makeAntennaGroup()
{
    auto* box = new QGroupBox(tr("Antenna (horizontal polarization)"));
    auto* form = formIn(box);

    m_frequency = numberField(QStringLiteral("terrainFrequency"), tr("Frequency"), 1.8, 54.0, 3, 0.1);
    m_frequency->setSuffix(tr(" MHz"));
    m_frequency->setValue(14.2);
    connect(m_frequency, &QDoubleSpinBox::valueChanged, this, &TerrainAnalysisWindow::pushStation);
    form->addRow(tr("Frequency:"), m_frequency);

    m_antenna = new QComboBox;
    m_antenna->setObjectName(QStringLiteral("terrainAntenna"));
    m_antenna->setAccessibleName(tr("Antenna type"));
    const auto add = [this](const QString& name, TerrainAntenna type) {
        m_antenna->addItem(name, static_cast<int>(type));
    };
    add(tr("Dipole"), TerrainAntenna::Dipole);
    add(tr("2-element Yagi"), TerrainAntenna::Yagi2);
    add(tr("3-element Yagi"), TerrainAntenna::Yagi3);
    add(tr("4-element Yagi"), TerrainAntenna::Yagi4);
    add(tr("5-element Yagi"), TerrainAntenna::Yagi5);
    add(tr("6-element Yagi"), TerrainAntenna::Yagi6);
    add(tr("8-element Yagi"), TerrainAntenna::Yagi8);
    connect(m_antenna, &QComboBox::currentIndexChanged, this, &TerrainAnalysisWindow::pushStation);
    form->addRow(tr("Type:"), m_antenna);

    m_units = new QComboBox;
    m_units->setObjectName(QStringLiteral("terrainUnits"));
    m_units->setAccessibleName(tr("Units"));
    m_units->addItem(tr("Feet"), false);
    m_units->addItem(tr("Meters"), true);
    m_units->setCurrentIndex(m_metric ? 1 : 0);
    connect(m_units, &QComboBox::currentIndexChanged, this, [this] {
        const double before = perFoot();
        m_metric = m_units->currentData().toBool();
        m_model->setMetric(m_metric);
        m_loading = true;
        std::array<double, kTerrainMaxElements> feet{};
        for (std::size_t i = 0; i < m_heights.size(); ++i) {
            feet[i] = m_heights[i].spin->value() / before;
        }
        showUnits();
        for (std::size_t i = 0; i < m_heights.size(); ++i) {
            m_heights[i].spin->setValue(feet[i] * perFoot());
        }
        m_loading = false;
        pushStation();
        showTerrain();
    });
    form->addRow(tr("Units:"), m_units);

    for (std::size_t i = 0; i < m_heights.size(); ++i) {
        Height& height = m_heights[i];
        const int number = static_cast<int>(i) + 1;
        height.spin = numberField(QStringLiteral("terrainHeight%1").arg(number),
                                  tr("Antenna %1 height above ground").arg(number), 0.0,
                                  kTerrainMaxElementFt, 1, 5.0);
        auto* row = new QHBoxLayout;
        row->addWidget(height.spin, 1);
        height.reversed = new QCheckBox(tr("Out of phase"));
        height.reversed->setObjectName(QStringLiteral("terrainReversed%1").arg(number));
        height.reversed->setAccessibleName(tr("Antenna %1 out of phase").arg(number));
        row->addWidget(height.reversed);
        if (i == 0) {
            height.spin->setValue(m_metric ? 15.0 : 50.0);
            // Phase is relative to the first antenna; keep its room in the row.
            QSizePolicy policy = height.reversed->sizePolicy();
            policy.setRetainSizeWhenHidden(true);
            height.reversed->setSizePolicy(policy);
            height.reversed->hide();
        } else {
            height.spin->setSpecialValueText(tr("None"));
            height.reversed->setEnabled(false);
        }
        connect(height.spin, &QDoubleSpinBox::valueChanged, this, [this, i](double value) {
            if (i > 0) {
                m_heights[i].reversed->setEnabled(value > 0.0);
            }
            pushStation();
        });
        connect(height.reversed, &QCheckBox::toggled, this, &TerrainAnalysisWindow::pushStation);
        form->addRow(tr("Height %1:").arg(number), row);
    }
    return box;
}

QGroupBox* TerrainAnalysisWindow::makeGroundGroup()
{
    auto* box = new QGroupBox(tr("Soil and method"));
    auto* form = formIn(box);

    m_soil = new QComboBox;
    m_soil->setObjectName(QStringLiteral("terrainSoil"));
    m_soil->setAccessibleName(tr("Soil"));
    for (int i = 0; i < static_cast<int>(std::size(kSoils)); ++i) {
        m_soil->addItem(tr(kSoils[i].name), i);
    }
    m_soil->addItem(tr("Custom"), kCustomSoil);
    form->addRow(tr("Soil:"), m_soil);

    m_conductivity = numberField(QStringLiteral("terrainConductivity"), tr("Conductivity"), 0.0,
                                 100.0, 4, 0.001);
    m_conductivity->setSuffix(tr(" S/m"));
    m_conductivity->setValue(kSoils[0].conductivity);
    form->addRow(tr("Conductivity:"), m_conductivity);
    m_permittivity = numberField(QStringLiteral("terrainPermittivity"), tr("Dielectric constant"),
                                 kTerrainMinPermittivity, kTerrainMaxPermittivity, 1, 1.0);
    m_permittivity->setValue(kSoils[0].permittivity);
    form->addRow(tr("Dielectric:"), m_permittivity);

    connect(m_soil, &QComboBox::currentIndexChanged, this, [this] {
        const int index = m_soil->currentData().toInt();
        if (index == kCustomSoil) {
            return;
        }
        m_loading = true;
        m_conductivity->setValue(kSoils[index].conductivity);
        m_permittivity->setValue(kSoils[index].permittivity);
        m_loading = false;
        pushStation();
    });
    const auto edited = [this] {
        if (!m_loading) {
            const QSignalBlocker block(m_soil);
            m_soil->setCurrentIndex(m_soil->findData(kCustomSoil));
            pushStation();
        }
    };
    connect(m_conductivity, &QDoubleSpinBox::valueChanged, this, edited);
    connect(m_permittivity, &QDoubleSpinBox::valueChanged, this, edited);

    m_method = new QComboBox;
    m_method->setObjectName(QStringLiteral("terrainMethod"));
    m_method->setAccessibleName(tr("Calculation method"));
    m_method->addItem(tr("Full wave"), static_cast<int>(TerrainModel::FullWave));
    m_method->addItem(tr("Rays"), static_cast<int>(TerrainModel::LossyGround));
    m_method->setAccessibleDescription(
        tr("Full wave is the more accurate on most terrain. Rays can be better where the ground "
           "falls away steeply. Where the two differ, trust neither too much."));
    m_method->setToolTip(m_method->accessibleDescription());
    connect(m_method, &QComboBox::currentIndexChanged, this, &TerrainAnalysisWindow::pushStation);
    form->addRow(tr("Method:"), m_method);
    return box;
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
        CanonMessageBox box(tr("Open Terrain Profile"), text, this);
        box.setDefaultButton(box.addButton(tr("OK"), CanonMessageBox::Role::Accept));
        box.exec();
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

    TerrainProfileError error = m_model->useFile(data, std::nullopt);
    if (error == TerrainProfileError::UnitsMissing) {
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
        error = m_model->useFile(data, box.clickedButton() == feet ? TerrainUnits::Feet
                                                                   : TerrainUnits::Meters);
    }
    if (error == TerrainProfileError::None) {
        return;
    }
    m_fileName = previousName;
    switch (error) {
    case TerrainProfileError::BadPoints:
        complain(tr("This is not a usable terrain profile. It needs at least two points, and the "
                    "distances must start at 0 and rise."));
        break;
    case TerrainProfileError::OutOfRange:
        complain(tr("The profile is too long or too high. It can reach 50,000 ft (15.2 km) and "
                    "hold %1 points, with 20,000 ft (6.1 km) between its lowest and highest.")
                     .arg(kTerrainMaxPoints));
        break;
    case TerrainProfileError::TooLarge:
        complain(tr("The file is too large to be a terrain profile."));
        break;
    default:
        complain(tr("The file holds something other than distances and heights."));
        break;
    }
}

void TerrainAnalysisWindow::fetchMap()
{
    const auto position = parsePosition(m_position->text());
    if (!position) {
        setMapStatus(tr("Enter the position as latitude, longitude, for example "
                        "38.8977, -77.0365."), true);
        return;
    }
    m_fetchedPosition = m_position->text();
    m_fetch->setEnabled(false);
    setMapStatus(tr("Getting the terrain..."), false);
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

void TerrainAnalysisWindow::showUnits()
{
    for (std::size_t i = 0; i < m_heights.size(); ++i) {
        QDoubleSpinBox* spin = m_heights[i].spin;
        spin->setRange(i == 0 ? 1.0 : 0.0, std::floor(kTerrainMaxElementFt * perFoot()));
        spin->setSingleStep(m_metric ? 1.0 : 5.0);
        spin->setSuffix(QLatin1Char(' ') + heightUnit());
    }
}

void TerrainAnalysisWindow::pushStation()
{
    if (m_loading) {
        return;
    }
    TerrainAnalysisModel::Station station;
    station.frequencyMhz = m_frequency->value();
    station.antenna = static_cast<TerrainAntenna>(m_antenna->currentData().toInt());
    station.elements.clear();
    for (const Height& height : m_heights) {
        if (height.spin->value() > 0.0) {
            station.elements.push_back({std::min(height.spin->value() / perFoot(),
                                                 kTerrainMaxElementFt),
                                        height.reversed->isChecked()});
        }
    }
    station.ground = {m_permittivity->value(), m_conductivity->value()};
    station.method = static_cast<TerrainModel>(m_method->currentData().toInt());
    m_model->setStation(station);
    showTerrain();
}

QString TerrainAnalysisWindow::curveName() const
{
    QStringList heights;
    for (const Height& height : m_heights) {
        if (height.spin->value() > 0.0) {
            QString text = decimal(height.spin->value(), 1);
            if (text.endsWith(QLatin1String(".0"))) {
                text.chop(2);
            }
            heights << (height.reversed->isChecked() ? QLatin1Char('-') + text : text);
        }
    }
    return tr("%1 MHz, %2, %3 %4, %5")
        .arg(decimal(m_frequency->value(), 3), m_antenna->currentText(),
             heights.join(QLatin1Char('/')), heightUnit(), m_terrainName->text());
}

void TerrainAnalysisWindow::showTerrain()
{
    const std::vector<TerrainPoint>& profile = m_model->profile();
    switch (m_model->source()) {
    case TerrainAnalysisModel::Source::Level:
        m_terrainName->setText(tr("Level ground"));
        break;
    case TerrainAnalysisModel::Source::File:
        m_terrainName->setText(m_fileName);
        break;
    case TerrainAnalysisModel::Source::Map:
        m_terrainName->setText(tr("Map, bearing %1°").arg(decimal(m_model->bearing(), 0)));
        break;
    }
    const bool fromMap = m_model->source() == TerrainAnalysisModel::Source::Map;
    m_attribution->setVisible(fromMap);
    m_credit->setVisible(fromMap);

    const double reach = profile.back().distanceFt * perFoot();
    const bool kilometers = m_metric && reach >= 2000.0;
    const double distanceScale = kilometers ? perFoot() / 1000.0 : perFoot();
    TerrainPlot::Curve ground{tr("Ground"), {}, QStringLiteral("color.canon.category.teal"), {},
                              2.0, true};
    double low = profile.front().heightFt * perFoot();
    double high = low;
    for (const TerrainPoint& point : profile) {
        const double height = point.heightFt * perFoot();
        ground.points.append({point.distanceFt * distanceScale, height});
        low = std::min(low, height);
        high = std::max(high, height);
    }
    const double base = profile.front().heightFt * perFoot();
    const double lowest = low;
    const double highest = high;
    QPolygonF mast{{0.0, base}};
    for (const Height& height : m_heights) {
        if (height.spin->value() > 0.0) {
            mast.append({0.0, base + height.spin->value()});
            high = std::max(high, base + height.spin->value());
        }
    }
    std::sort(mast.begin(), mast.end(),
              [](const QPointF& a, const QPointF& b) { return a.y() < b.y(); });
    // Level ground is not stretched into hills.
    const double least = m_metric ? 30.0 : 100.0;
    const double range = std::max(high - low, least);
    const double end = profile.back().distanceFt * distanceScale;
    m_profilePlot->setAxes(
        {kilometers ? tr("Distance from the antenna, km")
                    : tr("Distance from the antenna, %1").arg(heightUnit()),
         -0.012 * end, end, TerrainPlot::gridStep(end, 8)},
        {tr("Height, %1").arg(heightUnit()), low - 0.15 * range, low + 1.1 * range,
         TerrainPlot::gridStep(1.25 * range, 5)});
    m_profilePlot->setCurves({ground}, mast);
    m_profilePlot->setSummary(
        tr("%1. %2 %3 long, from %4 to %5 %3 high, %6 %3 at the antenna.")
            .arg(m_terrainName->text(), decimal(reach, 0), heightUnit(), decimal(lowest, 0),
                 decimal(highest, 0), decimal(base, 0)));
}

void TerrainAnalysisWindow::showPatterns()
{
    const std::optional<TerrainPattern>& pattern = m_model->pattern();
    const std::optional<TerrainPattern>& level = m_model->levelPattern();
    const bool isLevel = m_model->source() == TerrainAnalysisModel::Source::Level;

    QList<TerrainPlot::Curve> curves;
    if (pattern) {
        curves.append({isLevel ? tr("Level ground") : tr("This terrain"), gainLine(*pattern),
                       QStringLiteral("color.canon.cyan"), {}, 3.0});
    }
    if (level && !isLevel) {
        curves.append({tr("Level ground"), gainLine(*level), QStringLiteral("color.canon.muted"),
                       {4.0, 3.0}, 2.0});
    }
    for (qsizetype i = 0; i < m_kept.size(); ++i) {
        const KeptStyle& style = keptStyle(i);
        curves.append({tr("%1: %2").arg(i + 1).arg(m_kept[i].name), gainLine(m_kept[i].pattern),
                       QLatin1String(style.token), style.dashes, 2.0});
    }
    double strongest = -100.0;
    for (const TerrainPlot::Curve& curve : curves) {
        for (const QPointF& point : curve.points) {
            strongest = std::max(strongest, point.y());
        }
    }
    const double top = curves.isEmpty() ? 20.0 : 5.0 * std::ceil((strongest + 0.5) / 5.0);
    m_gainPlot->setAxes({tr("Takeoff angle, degrees"), 0.0, 35.0, 5.0},
                        {tr("Gain, dBi"), top - kGainRangeDb, top, 5.0});
    m_gainPlot->setCurves(curves);
    m_gainPlot->setDimmed(m_model->isCalculating());

    QString text;
    if (m_model->isCalculating()) {
        text = tr("Calculating...");
    } else if (!pattern) {
        text = tr("This terrain could not be calculated.");
    } else {
        const auto peak = [](const TerrainPattern& p) {
            const std::size_t i = strongestAngle(p);
            return tr("%1 dBi at %2°").arg(decimal(p.gainDbi[i], 1),
                                           decimal(TerrainPattern::angleDegrees(i), 2));
        };
        text = tr("Strongest: %1").arg(peak(*pattern));
        if (level && !isLevel) {
            text += tr("   (level ground: %1)").arg(peak(*level));
        }
    }
    m_peak->setText(text);

    const bool full = m_kept.size() >= kMaxKept;
    m_keep->setEnabled(pattern && !m_model->isCalculating() && !full);
    const QString why = full ? tr("%1 curves are kept. Clear them to keep another.").arg(kMaxKept)
                             : tr("Keeps this curve on the plot while you try other heights, "
                                  "bands or directions.");
    m_keep->setToolTip(why);
    m_keep->setAccessibleDescription(why);
    m_clearKept->setEnabled(!m_kept.isEmpty());
    showReadout();
}

void TerrainAnalysisWindow::showReadout()
{
    const std::size_t index = std::clamp<std::size_t>(
        static_cast<std::size_t>(std::lround(m_gainPlot->marker() / TerrainPattern::kStepDegrees)),
        kFirstAngle + 1, TerrainPattern::kAngles) - 1;
    const auto gain = [index](const TerrainPattern& p) {
        return tr("%1 dBi").arg(decimal(p.gainDbi[index], 1));
    };
    QStringList parts;
    if (!m_model->isCalculating()) {
        const bool isLevel = m_model->source() == TerrainAnalysisModel::Source::Level;
        if (m_model->pattern()) {
            parts << gain(*m_model->pattern());
        }
        if (m_model->levelPattern() && !isLevel) {
            parts << tr("level ground: %1").arg(gain(*m_model->levelPattern()));
        }
        for (qsizetype i = 0; i < m_kept.size(); ++i) {
            parts << tr("curve %1: %2").arg(i + 1).arg(gain(m_kept[i].pattern));
        }
    }
    const QString readout = parts.isEmpty()
        ? QString()
        : tr("At %1°: %2").arg(decimal(TerrainPattern::angleDegrees(index), 2),
                               parts.join(QStringLiteral(", ")));
    m_readout->setText(readout);
    m_gainPlot->setSummary(readout.isEmpty() ? m_peak->text()
                                             : m_peak->text() + QStringLiteral(". ") + readout);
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
