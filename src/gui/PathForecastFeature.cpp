#include "PathForecastFeature.h"

#include "ComboStyle.h"
#include "GuardedSlider.h"
#include "PathForecastCaption.h"
#include "PathForecastTable.h"
#include "core/PathForecastSettings.h"
#include "core/PathReportCollector.h"
#include "core/SettingsPaths.h"
#include "core/ThemeManager.h"
#include "map/MapDisplayWidget.h"

#include <QAccessible>
#include <QCheckBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {
// Of the map and table together. Below it, the table would leave a strip of map.
constexpr int kRoomForTable = 520;
} // namespace

PathForecastFeature::PathForecastFeature(QWidget* dialog)
    : QObject(dialog)
    , m_controller(new PathForecastController(this))
{
    buildControls(dialog);
    buildTablePanel(dialog);
    m_caption = new PathForecastCaption(dialog);

    m_controller->setBand(PathForecast::bandIndex(PathForecastSettings::bandMeters()));
    m_band->setCurrentIndex(m_controller->band());
    m_show->setChecked(PathForecastSettings::layerShown());
    chooseDestination(PathForecastSettings::destination(), false);
    readPower();

    connect(m_show, &QCheckBox::toggled, this, [this](bool on) {
        PathForecastSettings::setLayerShown(on);
        applyShown();
    });
    connect(m_band, &QComboBox::currentIndexChanged, m_controller,
            &PathForecastController::setBand);
    connect(m_band, &QComboBox::activated, this, [](int row) {
        PathForecastSettings::setBandMeters(PathForecast::kBandMeters[static_cast<size_t>(row)]);
    });
    connect(m_hour, &QComboBox::currentIndexChanged, this,
            [this](int column) { m_controller->setHour(m_controller->firstHour() + column); });
    connect(m_table, &PathForecastTableView::cellChosen, this, [this](int row, int column) {
        if (row != m_controller->band()) {
            PathForecastSettings::setBandMeters(
                PathForecast::kBandMeters[static_cast<size_t>(row)]);
        }
        m_controller->setBand(row);
        const auto& table = m_controller->table();
        m_controller->setHour((table ? table->firstHour : m_controller->firstHour()) + column);
    });
    connect(m_controller, &PathForecastController::bestShown, this, [](int row) {
        PathForecastSettings::setBandMeters(PathForecast::kBandMeters[static_cast<size_t>(row)]);
    });
    connect(m_power, &QSpinBox::valueChanged, this, &PathForecastFeature::enterPower);
    connect(m_fold, &QToolButton::clicked, this, [this] {
        m_tableWanted = !tableOpen();
        refresh();
    });
    connect(m_place, &QLineEdit::editingFinished, this, &PathForecastFeature::enterDestination);
    connect(m_clear, &QPushButton::clicked, this, [this] {
        PathForecastSettings::setDestination(std::nullopt);
        chooseDestination(std::nullopt, false);
    });
    connect(m_controller, &PathForecastController::changed, this, &PathForecastFeature::refresh);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            &PathForecastFeature::readColors);
    readColors();
    refresh();
}

QList<QWidget*> PathForecastFeature::tabOrder() const
{
    return {m_show, m_band, m_hour, m_place, m_clear, m_power, m_fold, m_table};
}

void PathForecastFeature::buildControls(QWidget* dialog)
{
    m_controls = new QGroupBox(tr("Path forecast"), dialog);
    // The notes stay out of the form: QFormLayout keeps the old height of a
    // wrapped label when its text grows.
    auto* section = new QVBoxLayout(m_controls);
    section->setContentsMargins(6, 6, 6, 6);
    section->setSpacing(4);
    m_form = new QFormLayout();
    m_form->setContentsMargins(0, 0, 0, 0);
    m_form->setHorizontalSpacing(6);
    m_form->setVerticalSpacing(4);
    m_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_form->setRowWrapPolicy(QFormLayout::WrapLongRows);

    m_show = new QCheckBox(tr("Show forecast"), m_controls);
    m_show->setObjectName(QStringLiteral("pathForecastShow"));
    m_show->setAccessibleName(tr("Show path forecast"));
    m_show->setAccessibleDescription(
        tr("Colors the map by the chance that your signal is reported from there."));
    m_show->setToolTip(m_show->accessibleDescription());

    m_band = new GuardedComboBox(m_controls);
    m_band->setObjectName(QStringLiteral("pathForecastBand"));
    m_band->setAccessibleName(tr("Forecast band"));
    m_band->setToolTip(tr("The band the map shows. This does not tune the radio."));
    m_band->setAccessibleDescription(m_band->toolTip());
    for (int row = 0; row < PathForecast::kBandCount; ++row) {
        m_band->addItem(PathForecastText::band(row));
    }
    applyComboStyle(m_band);

    m_hour = new GuardedComboBox(m_controls);
    m_hour->setObjectName(QStringLiteral("pathForecastHour"));
    m_hour->setAccessibleName(tr("Forecast hour, UTC"));
    m_hour->setToolTip(tr("The hour the map shows, in UTC"));
    applyComboStyle(m_hour);

    m_place = new QLineEdit(m_controls);
    m_place->setObjectName(QStringLiteral("pathForecastDestination"));
    m_place->setAccessibleName(tr("Forecast destination"));
    m_place->setProperty("aetherAutomationEditCommit", true);
    m_place->setPlaceholderText(tr("PM95 or 35.7, 139.7"));
    m_place->setToolTip(tr("A grid locator, or latitude and longitude in degrees with north and "
                           "east positive. Clicking the map works too."));
    m_place->setAccessibleDescription(m_place->toolTip());
    m_clear = new QPushButton(tr("Clear"), m_controls);
    m_clear->setObjectName(QStringLiteral("pathForecastClear"));
    m_clear->setAccessibleName(tr("Clear forecast destination"));
    m_clear->setAutoDefault(false);
    auto* place = new QHBoxLayout();
    place->setSpacing(6);
    place->addWidget(m_place, 1);
    place->addWidget(m_clear);

    m_power = new QSpinBox(m_controls);
    m_power->setObjectName(QStringLiteral("pathForecastPower"));
    m_power->setRange(0, PathForecastStation::kMaxPowerDbm);
    m_power->setSuffix(tr(" dBm"));
    m_power->setKeyboardTracking(false);
    m_power->setAccessibleName(tr("Forecast transmit power"));
    m_power->setToolTip(tr("The power you transmit with. It starts as the one reported for the WSPR "
                           "beacon and follows it until you change it here. This does not change "
                           "the radio's power."));
    m_power->setAccessibleDescription(m_power->toolTip());

    m_historyOffer = new QLabel(tr("With this on, the path forecast learns your station."), dialog);
    m_historyOffer->setObjectName(QStringLiteral("pathForecastHistoryOffer"));
    m_historyOffer->setWordWrap(true);
    m_historyOffer->hide();

    m_notes = new QLabel(m_controls);
    m_notes->setObjectName(QStringLiteral("pathForecastNotes"));
    m_notes->setWordWrap(true);

    m_form->addRow(m_show);
    m_form->addRow(tr("Band:"), m_band);
    m_form->addRow(tr("Hour (UTC):"), m_hour);
    m_form->addRow(tr("To:"), place);
    m_form->addRow(tr("Power:"), m_power);
    section->addLayout(m_form);
    section->addWidget(m_notes);
}

void PathForecastFeature::buildTablePanel(QWidget* dialog)
{
    m_tablePanel = new QWidget(dialog);
    m_fold = new QToolButton(m_tablePanel);
    m_fold->setObjectName(QStringLiteral("pathForecastFold"));
    m_fold->setAutoRaise(true);
    m_fold->setFixedSize(22, 20);
    ThemeManager::instance().applyStyleSheet(
        m_fold, QStringLiteral("QToolButton { border: none; padding: 0px; background: transparent; }"
                               "QToolButton:hover, QToolButton:focus"
                               " { background: {{color.canon.nested}}; }"));
    m_title = new QLabel(m_tablePanel);
    m_title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // the legend comes first
    m_title->setObjectName(QStringLiteral("pathForecastTitle"));
    ThemeManager::instance().applyStyleSheet(
        m_title, QStringLiteral("QLabel { color: {{color.canon.ink}}; font-weight: 600; }"));
    m_legend = new PathForecastLegend(m_tablePanel);
    m_table = new PathForecastTableView(m_tablePanel);
    m_table->setObjectName(QStringLiteral("pathForecastTable"));
    m_title->setBuddy(m_table);
    m_tableNote = new QLabel(m_tablePanel);
    m_tableNote->setObjectName(QStringLiteral("pathForecastTableNote"));
    m_tableNote->setWordWrap(true);
    m_tableNote->setTextFormat(Qt::PlainText);
    auto* top = new QHBoxLayout();
    top->addWidget(m_fold);
    top->addWidget(m_title, 1);
    top->addWidget(m_legend);
    auto* layout = new QVBoxLayout(m_tablePanel);
    layout->setContentsMargins(4, 4, 4, 0);
    layout->setSpacing(2);
    layout->addLayout(top);
    layout->addWidget(m_tableNote);
    layout->addWidget(m_table);
}

void PathForecastFeature::attach(MapDisplayWidget* map, PropForecastClient* client)
{
    m_map = map;
    m_tablePanel->parentWidget()->installEventFilter(this);
    map->setCaption(m_caption);
    m_controller->setPropForecast(client);
    connect(map, &MapDisplayWidget::homePositionChanged, this, &PathForecastFeature::readStation);
    connect(map, &MapDisplayWidget::mapClicked, this, [this](double lat, double lon) {
        if (m_controller->state() != PathForecastState::Off) {
            PathForecastSettings::setDestination(PathForecastPosition{lat, lon});
            chooseDestination(PathForecastPosition{lat, lon}, true);
        }
    });
    connect(m_controller, &PathForecastController::heatChanged, map, [this] {
        m_map->setForecastHeat(m_controller->heat(), PathForecastHeat::bounds());
    });
    readStation();
}

void PathForecastFeature::setCollector(PathReportCollector* collector)
{
    m_controller->setCollector(collector);
}

QWidget* PathForecastFeature::historyOffer() const
{
    return m_historyOffer;
}

QWidget* PathForecastFeature::powerField() const
{
    return m_power;
}

void PathForecastFeature::setBeaconPower(int dbm)
{
    m_beaconPowerDbm = dbm;
    readPower();
}

void PathForecastFeature::enterPower(int dbm)
{
    // The beacon's own value means: follow the beacon again.
    PathForecastSettings::setPowerDbm(dbm == m_beaconPowerDbm ? std::nullopt : std::optional(dbm));
    readPower();
}

void PathForecastFeature::readPower()
{
    const int dbm = PathForecastSettings::powerDbm().value_or(m_beaconPowerDbm);
    const QSignalBlocker blocker(m_power);
    m_power->setValue(dbm);
    m_controller->setPower(dbm);
    refresh();
}

bool PathForecastFeature::tableOpen() const
{
    return m_tableWanted.value_or(m_tablePanel->parentWidget()->height() >= kRoomForTable);
}

bool PathForecastFeature::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Resize && !m_tableWanted
        && tableOpen() != (m_fold->arrowType() == Qt::DownArrow)) {
        refresh();
    }
    return QObject::eventFilter(watched, event);
}

void PathForecastFeature::setWindowOpen(bool open)
{
    m_windowOpen = open;
    applyShown();
}

void PathForecastFeature::applyShown()
{
    m_controller->setActive(m_windowOpen && m_show->isChecked());
}

void PathForecastFeature::enterDestination()
{
    // Leaving the field without typing must not replace a clicked point with
    // the center of its grid square.
    if (!m_place->isModified()) {
        return;
    }
    const QString text = m_place->text().trimmed();
    const std::optional<PathForecastPosition> place = PathForecastPlaces::parse(text);
    if (!place && !text.isEmpty()) {
        m_entryProblem = tr("\"%1\" is not a locator like PM95 or coordinates like 35.7, 139.7.")
                             .arg(text);
        refresh();
        return;
    }
    PathForecastSettings::setDestination(place);
    chooseDestination(place, true);
}

void PathForecastFeature::chooseDestination(const std::optional<PathForecastPosition>& place,
                                            bool showBest)
{
    m_entryProblem.clear();
    m_placeName.clear();
    if (place) {
        if (m_countries.isEmpty()) {
            CtyDatParser parser;
            parser.loadFromResource(QStringLiteral(":/cty.dat"));
            m_countries = parser.entities();
        }
        m_placeName = PathForecastPlaces::name(*place, m_countries);
    }
    m_place->setText(place ? PathForecastPlaces::locator(*place) : QString());
    m_controller->setDestination(place, showBest);
    refresh();
}

void PathForecastFeature::readColors()
{
    QVector<PathForecastHeat::Stop> stops;
    for (const ThemeGradientStop& stop :
         ThemeManager::instance().gradient(QStringLiteral("color.map.forecast.ramp")).stops) {
        stops.append({stop.at, stop.color});
    }
    m_legend->setStops(stops);
    m_table->setStops(stops);
    m_controller->setColors(stops);
    m_caption->update();
}

void PathForecastFeature::readStation()
{
    const std::optional<PathForecastPosition> before = m_controller->station();
    m_controller->setStation(
        m_map->hasHomePosition()
            ? std::optional(PathForecastPosition{m_map->homeLat(), m_map->homeLon()})
            : std::nullopt);
    if (m_controller->station() != before || m_homeLabel != m_map->homeLabel()) {
        m_homeLabel = m_map->homeLabel();
        refresh();
    }
}

void PathForecastFeature::refreshHours()
{
    const qint64 first = m_controller->firstHour();
    const QSignalBlocker blocker(m_hour);
    if (m_hour->count() == 0 || m_hour->itemData(0).toLongLong() != first) {
        m_hour->clear();
        for (int column = 0; column < PathForecastTable::kHours; ++column) {
            m_hour->addItem(PathForecastText::hour(first + column), first + column);
        }
    }
    m_hour->setCurrentIndex(static_cast<int>(m_controller->hour() - first));
}

void PathForecastFeature::refresh()
{
    const PathForecastState state = m_controller->state();
    const bool on = state != PathForecastState::Off;
    const bool usable = on && state != PathForecastState::NoWeights
        && state != PathForecastState::WrongWeights && state != PathForecastState::NoStation;
    for (int row = 1; row < m_form->rowCount(); ++row) {
        m_form->setRowVisible(row, on);
    }
    const PathForecastLearning& learning = m_controller->learning();
    const QString notes =
        PathForecastText::power(m_power->value(), !PathForecastSettings::powerDbm()) + QLatin1Char(' ')
        + PathForecastText::learning(learning, m_controller->firstHour() - 1) + QLatin1Char(' ')
        + PathForecastText::conditions(m_controller->conditions());
    m_notes->setText(PathForecastText::colors() + QStringLiteral("\n\n") + notes);
    m_historyOffer->setVisible(on && !learning.collecting && PathReportCollector::isSupported());
    m_notes->setVisible(usable);
    m_clear->setEnabled(m_controller->destination().has_value());

    if (on) {
        refreshHours();
        const QSignalBlocker blocker(m_band);
        m_band->setCurrentIndex(m_controller->band());
    }

    const bool ready = state == PathForecastState::Ready;
    const auto& destination = m_controller->destination();
    const auto& table = m_controller->table();
    if (ready) {
        m_tableName = m_placeName;
    }
    m_table->setTable(table);
    // The colors on the map need their legend whether or not there is a table.
    const bool tabled = usable && table;
    const bool open = tableOpen();
    QString problem = m_entryProblem;
    if (problem.isEmpty()) {
        problem = state == PathForecastState::Calculating && destination
            ? tr("Calculating the forecast to %1…").arg(m_placeName)
            : PathForecastText::problem(state, SettingsPaths::pathForecastWeightsPath());
    }
    m_tablePanel->setVisible(on);
    m_legend->setVisible(usable);
    m_table->setVisible(tabled && open);
    m_fold->setVisible(tabled);
    m_fold->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    m_fold->setAccessibleName(open ? tr("Hide the forecast table") : tr("Show the forecast table"));
    m_fold->setToolTip(m_fold->accessibleName());
    m_tableNote->setText(problem.isEmpty() && table ? PathForecastText::area(*table) : problem);
    m_tableNote->setVisible(!m_tableNote->text().isEmpty());
    if (!tabled) {
        m_title->setText(tr("Chance of being reported"));
    }
    PathForecastText::Headline headline;
    if (tabled) {
        const QString grid = PathForecastPlaces::locator(table->place);
        const QString place = m_tableName == grid ? grid : tr("%1 (%2)").arg(m_tableName, grid);
        m_title->setText(open ? tr("To %1, % by UTC hour").arg(m_tableName)
                              : tr("To %1").arg(m_tableName));
        m_title->setToolTip(tr("To %1").arg(place));
        m_table->setAccessibleName(tr("Chance to %1 by band and hour").arg(place));
        m_table->setAccessibleDescription(PathForecastText::area(*table) + QLatin1Char(' ') + notes);
        m_table->showCell(m_controller->band(),
                          static_cast<int>(m_controller->hour() - table->firstHour));
    }
    if (ready) {
        headline = PathForecastText::headline(*table, m_placeName);
    }
    m_caption->setHeadline(headline);
    announce(on ? (ready && m_entryProblem.isEmpty() ? headline.plain() : problem) : QString());

    if (m_map) {
        PathForecastRoute route;
        if (usable && destination) {
            route.station = *m_controller->station();
            route.destination = destination;
            route.stationLabel = m_map->homeLabel().isEmpty() ? tr("Your station") : QString();
            route.destinationLabel = m_placeName;
        }
        m_map->setForecastRoute(route);
    }
}

void PathForecastFeature::announce(const QString& text)
{
    if (text.isEmpty() || m_announced == text) {
        return;
    }
    m_announced = text;
    if (QAccessible::isActive()) {
        QAccessibleAnnouncementEvent event(m_table, text);
        event.setPoliteness(QAccessible::AnnouncementPoliteness::Polite);
        QAccessible::updateAccessibility(&event);
    }
}

} // namespace AetherSDR
