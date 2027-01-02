#include "SatelliteApplet.h"
#include "TileGlass.h"

#include "core/LogManager.h"
#include "core/SatelliteSettings.h"
#include "core/ThemeManager.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QShowEvent>
#include <QSpinBox>
#include <QVBoxLayout>

#include <QAccessible>
#include <QAccessibleWidget>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace AetherSDR {

namespace {
QAccessibleInterface* satelliteSkyAccessibility(const QString&, QObject* object);
}

// North up, east right, horizon at the rim.
class SkyPlotWidget : public QWidget {
public:
    explicit SkyPlotWidget(QWidget* parent)
        : QWidget(parent)
    {
        static const bool installed = [] {
            QAccessible::installFactory(satelliteSkyAccessibility);
            return true;
        }();
        Q_UNUSED(installed);
        setFixedHeight(132);
        setObjectName(QStringLiteral("satelliteSky"));
        ThemeManager::instance().declareWidgetTokens(this,
            {QStringLiteral("color.border.subtle"), QStringLiteral("color.border.strong"),
             QStringLiteral("color.text.secondary"), QStringLiteral("color.accent"),
             QStringLiteral("color.text.primary")});
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
                this, qOverload<>(&QWidget::update));
        setAccessibleName(tr("Sky plot of the pass"));
    }

    void setPass(const QVector<QPointF>& track, std::optional<QPointF> position)
    {
        m_track = track;
        m_position = position;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const auto color = [this](const char* token) {
            return ThemeManager::instance().color(this, QLatin1String(token));
        };
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double radius = std::min(width(), height()) / 2.0 - 13.0;
        const QPointF centre(width() / 2.0, height() / 2.0);

        p.setPen(QPen(color("color.border.subtle"), 1));
        p.drawEllipse(centre, radius / 3.0, radius / 3.0);
        p.drawEllipse(centre, radius * 2.0 / 3.0, radius * 2.0 / 3.0);
        p.drawLine(centre - QPointF(radius, 0), centre + QPointF(radius, 0));
        p.drawLine(centre - QPointF(0, radius), centre + QPointF(0, radius));
        p.setPen(QPen(color("color.border.strong"), 1));
        p.drawEllipse(centre, radius, radius);

        QFont f = font();
        f.setPixelSize(9);
        p.setFont(f);
        p.setPen(color("color.text.secondary"));
        const auto letter = [&](double dx, double dy, const QString& text) {
            const QPointF at = centre + QPointF(dx, dy) * (radius + 7.0);
            p.drawText(QRectF(at.x() - 7, at.y() - 7, 14, 14), Qt::AlignCenter, text);
        };
        letter(0, -1, tr("N"));
        letter(1, 0, tr("E"));
        letter(0, 1, tr("S"));
        letter(-1, 0, tr("W"));

        const auto place = [&](const QPointF& azEl) {
            const double r = radius * (90.0 - std::clamp(azEl.y(), 0.0, 90.0)) / 90.0;
            const double a = azEl.x() * std::numbers::pi / 180.0;
            return centre + QPointF(r * std::sin(a), -r * std::cos(a));
        };
        if (m_track.size() >= 2) {
            QPainterPath path(place(m_track.first()));
            for (const QPointF& point : m_track) {
                path.lineTo(place(point));
            }
            p.setBrush(Qt::NoBrush);
            if (tileglass::active(this)) {
                tileglass::drawLight(p, path, color("color.accent"), 1.6);
            } else {
                p.setPen(QPen(color("color.accent"), 2));
                p.drawPath(path);
            }
            // Open circle where it rises.
            p.setPen(QPen(color("color.accent"), 1.5));
            p.drawEllipse(place(m_track.first()), 3, 3);
        }
        if (m_position) {
            // The accent marks what is live (style guide). The ring keeps the
            // dot apart from the path of the same colour under it.
            p.setPen(QPen(color("color.text.primary"), 1));
            p.setBrush(color("color.accent"));
            p.drawEllipse(place(*m_position), 4.5, 4.5);
        }
    }

private:
    QVector<QPointF> m_track;
    std::optional<QPointF> m_position;
};

namespace {

// The plot is painted, so a screen reader gets what it shows as the Value:
// the satellite, where it is or will be, and how high it goes
// (docs/a11y.md, custom-painted widgets).
class SkyPlotAccessible final : public QAccessibleWidget {
public:
    explicit SkyPlotAccessible(SkyPlotWidget* plot) : QAccessibleWidget(plot, QAccessible::Graphic) {}
    QString text(QAccessible::Text role) const override
    {
        if (role == QAccessible::Value) {
            return widget()->accessibleDescription();
        }
        return QAccessibleWidget::text(role);
    }
};

QAccessibleInterface* satelliteSkyAccessibility(const QString&, QObject* object)
{
    if (auto* plot = dynamic_cast<SkyPlotWidget*>(object)) {
        return new SkyPlotAccessible(plot);
    }
    return nullptr;
}

}  // namespace

namespace {

QString duration(qint64 ms)
{
    const qint64 s = std::max<qint64>(0, (ms + 999) / 1000);
    const QLatin1Char zero('0');
    return s >= 3600
        ? QStringLiteral("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, zero).arg(s % 60, 2, 10, zero)
        : QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, zero);
}

QString compass(double az)
{
    static const char* const kPoints[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    return QLatin1String(kPoints[static_cast<int>(std::lround(az / 45.0)) % 8]);
}

QString frequency(double mhz, const QString& mode)
{
    return mhz > 0.0 ? QStringLiteral("%1 %2").arg(mhz, 0, 'f', 3).arg(mode).trimmed()
                     : QStringLiteral("—");
}

} // namespace

SatelliteApplet::SatelliteApplet(QWidget* parent)
    : CanonApplet(parent)
{
    setCloseButtonVisible(false);   // the applet panel shows and hides it
    // The canon scope: the base tokens below resolve to the canon palette.
    theme::setContainer(this, QStringLiteral("canon/applet"));
    QWidget* const body = bodyWidget();
    auto& theme = ThemeManager::instance();
    const QString secondary =
        QStringLiteral("QLabel { color: {{color.text.secondary}}; font-size: 10px; }");
    const QString button = QStringLiteral(
        "QPushButton { background: {{color.tile.key|color.background.1}}; "
        "color: {{color.tile.keyInk|color.text.primary}}; "
        "border: 1px solid {{color.tile.keyEdge|color.border.strong}}; border-radius: {{sizing.key.radius|3}}px; font-weight: {{style.keyWeight|400}}; font-size: 10px; "
        "padding: 3px 6px; }"
        "QPushButton:hover { background: {{color.tile.keyHover|color.background.2}}; }"
        "QPushButton:disabled { color: {{color.tile.off|color.text.label}}; }");
    const QString field = QStringLiteral(
        "QLineEdit, QSpinBox { background: {{color.tile.well|color.background.0}}; color: {{color.text.primary}}; "
        "border: 1px solid {{color.tile.line|color.border.strong}}; border-radius: 3px; font-size: 10px; "
        "padding: 2px 4px; }");

    // Every pass reaches the horizon height, so a lower setting would do nothing.
    m_minElevation = std::max(SatelliteSettings::minElevation(), static_cast<int>(kHorizonDeg));
    m_typedStation = SatelliteSettings::station();

    auto* root = new QVBoxLayout(body);
    root->setContentsMargins(6, 4, 6, 6);
    root->setSpacing(4);

    m_passArea = new QWidget(body);
    auto* pass = new QVBoxLayout(m_passArea);
    pass->setContentsMargins(0, 0, 0, 0);
    pass->setSpacing(3);

    auto* head = new QHBoxLayout;
    m_name = new QLabel(m_passArea);
    m_name->setObjectName(QStringLiteral("satelliteName"));
    m_name->setTextFormat(Qt::PlainText);
    theme.applyStyleSheet(m_name, QStringLiteral(
        "QLabel { color: {{color.text.primary}}; font-size: 13px; font-weight: bold; }"));
    m_countdown = new QLabel(m_passArea);
    m_countdown->setObjectName(QStringLiteral("satelliteCountdown"));
    m_countdown->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    theme.applyStyleSheet(m_countdown, QStringLiteral(
        "QLabel { color: {{color.text.primary}}; font-size: 12px; }"));
    head->addWidget(m_name, 1);
    head->addWidget(m_countdown);
    pass->addLayout(head);

    m_sky = new SkyPlotWidget(m_passArea);
    pass->addWidget(m_sky);

    auto* grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(1);
    grid->setColumnStretch(1, 1);
    m_position = addRow(grid, 0, tr("Direction"), "satellitePosition");
    m_peak = addRow(grid, 1, tr("Highest"), "satellitePeak");
    m_down = addRow(grid, 2, tr("Downlink"), "satelliteDownlink");
    m_up = addRow(grid, 3, tr("Uplink"), "satelliteUplink");
    const QString restTip = tr("Published frequency, in MHz. Doppler shift is not included.");
    m_down->setToolTip(restTip);
    m_up->setToolTip(restTip);
    pass->addLayout(grid);

    m_note = new QLabel(m_passArea);
    m_note->setObjectName(QStringLiteral("satelliteNote"));
    m_note->setTextFormat(Qt::PlainText);
    m_note->setWordWrap(true);
    theme.applyStyleSheet(m_note, secondary);
    pass->addWidget(m_note);

    auto* boxes = new QHBoxLayout;
    boxes->setSpacing(4);
    for (int i = 0; i < static_cast<int>(m_passButtons.size()); ++i) {
        auto* box = new QPushButton(m_passArea);
        box->setObjectName(QStringLiteral("satellitePass%1").arg(i + 1));
        box->setAccessibleName(tr("Pass %1").arg(i + 1));
        box->setCheckable(true);
        // Equal thirds, whatever the names are.
        box->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        box->setFixedHeight(34);
        theme.applyStyleSheet(box, QStringLiteral(
            "QPushButton { background: {{color.tile.key|color.background.1}}; "
            "color: {{color.tile.inkSoft|color.text.secondary}}; "
            "border: 1px solid {{color.tile.keyEdge|color.border.strong}}; border-radius: {{sizing.key.radius|3}}px; font-weight: {{style.keyWeight|400}}; font-size: 10px; "
            "padding: 1px 2px; }"
            "QPushButton:hover { background: {{color.tile.keyHover|color.background.2}}; }"
            // The chosen box is not told apart by colour alone: its text is
            // bold and carries a mark (see updateDisplay).
            "QPushButton:checked { background: {{color.tile.on|color.background.2}}; "
            "color: {{color.tile.onInk|color.text.primary}}; border-color: {{color.tile.onEdge|color.accent}}; font-weight: bold; }"));
        connect(box, &QPushButton::clicked, this, [this, i]() { selectPass(i); });
        boxes->addWidget(box, 1);
        m_passButtons[i] = box;
    }
    pass->addLayout(boxes);

    m_later = new QLabel(m_passArea);
    m_later->setObjectName(QStringLiteral("satelliteLater"));
    m_later->setTextFormat(Qt::PlainText);
    m_later->setAccessibleName(tr("Later passes"));
    m_later->setWordWrap(true);     // a long name must not widen the panel
    theme.applyStyleSheet(m_later, secondary);
    pass->addWidget(m_later);
    root->addWidget(m_passArea);

    m_status = new QLabel(body);
    m_status->setObjectName(QStringLiteral("satelliteStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    theme.applyStyleSheet(m_status, secondary);
    root->addWidget(m_status);
    root->addStretch(1);    // popped out and tall, the messages stay by the passes

    m_settingsRow = new QWidget(body);
    auto* settings = new QGridLayout(m_settingsRow);
    settings->setContentsMargins(0, 0, 0, 0);
    settings->setVerticalSpacing(2);
    settings->setColumnStretch(0, 1);
    auto* lowLabel = new QLabel(tr("Lowest pass listed"), m_settingsRow);
    lowLabel->setWordWrap(true);
    theme.applyStyleSheet(lowLabel, secondary);
    m_minElevationSpin = new QSpinBox(m_settingsRow);
    m_minElevationSpin->setObjectName(QStringLiteral("satelliteMinElevation"));
    m_minElevationSpin->setAccessibleName(tr("Lowest pass to list, in degrees at its highest"));
    m_minElevationSpin->setRange(static_cast<int>(kHorizonDeg), SatelliteSettings::kMaxMinElevation);
    m_minElevationSpin->setSuffix(tr("°"));
    m_minElevationSpin->setToolTip(tr("The list of later passes leaves out any that stay below this height."));
    m_minElevationSpin->setValue(m_minElevation);
    m_minElevationSpin->setFixedWidth(56);
    theme.applyStyleSheet(m_minElevationSpin, field);
    lowLabel->setBuddy(m_minElevationSpin);
    settings->addWidget(lowLabel, 0, 0);
    settings->addWidget(m_minElevationSpin, 0, 1);

    m_stationEdit = new QLineEdit(m_settingsRow);
    m_stationEdit->setObjectName(QStringLiteral("satelliteStation"));
    m_stationEdit->setAccessibleName(tr("Station position: a locator, or latitude, longitude"));
    m_stationEdit->setPlaceholderText(tr("Locator, or latitude, longitude"));
    m_stationEdit->setToolTip(tr("Where the station is, for example FN20xq or 40.69, -74.04. "
                                 "It is used only on this computer and is sent nowhere."));
    m_stationEdit->setMaxLength(SatelliteSettings::kMaxStationLength);
    m_stationEdit->setText(m_typedStation);
    theme.applyStyleSheet(m_stationEdit, field);
    settings->addWidget(m_stationEdit, 1, 0, 1, 2);
    m_stationSource = new QLabel(m_settingsRow);
    m_stationSource->setObjectName(QStringLiteral("satelliteStationSource"));
    m_stationSource->setTextFormat(Qt::PlainText);
    m_stationSource->setWordWrap(true);
    theme.applyStyleSheet(m_stationSource, secondary);
    settings->addWidget(m_stationSource, 2, 0, 1, 2);
    root->addWidget(m_settingsRow);

    m_settingsButton = new QPushButton(tr("Settings"), body);
    m_settingsButton->setObjectName(QStringLiteral("satelliteSettingsButton"));
    m_settingsButton->setAccessibleName(tr("Satellite pass settings"));
    m_settingsButton->setCheckable(true);
    theme.applyStyleSheet(m_settingsButton, button);
    root->addWidget(m_settingsButton);

    connect(m_settingsButton, &QPushButton::toggled, this, &SatelliteApplet::showSettings);
    connect(m_stationEdit, &QLineEdit::editingFinished, this, &SatelliteApplet::acceptStation);
    connect(m_stationEdit, &QLineEdit::returnPressed, this, &SatelliteApplet::acceptStation);
    connect(m_minElevationSpin, &QSpinBox::valueChanged, this, [this](int degrees) {
        m_minElevation = degrees;
        SatelliteSettings::setMinElevation(degrees);
        updateDisplay(QDateTime::currentDateTimeUtc());
    });
    connect(&m_store, &SatelliteElementsStore::changed, this, [this]() {
        m_local.setElements(m_store.elements());
        refresh(QDateTime::currentDateTimeUtc());
    });
    m_tick.setInterval(1000);
    connect(&m_tick, &QTimer::timeout, this, [this]() { onTick(QDateTime::currentDateTimeUtc()); });

    applyStation();
    m_problem = m_local.notReady();
    // Open on the settings until there is a position to work from.
    const bool needsStation = !SatelliteLocal::parseStation(m_typedStation).has_value();
    m_settingsButton->setChecked(needsStation);
    showSettings(needsStation);
    updateDisplay(QDateTime::currentDateTimeUtc());
}

QLabel* SatelliteApplet::addRow(QGridLayout* grid, int row, const QString& name, const char* objectName)
{
    auto& theme = ThemeManager::instance();
    auto* key = new QLabel(name, m_passArea);
    theme.applyStyleSheet(key, QStringLiteral(
        "QLabel { color: {{color.text.secondary}}; font-size: 10px; }"));
    auto* value = new QLabel(m_passArea);
    value->setObjectName(QLatin1String(objectName));
    value->setTextFormat(Qt::PlainText);
    value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    theme.applyStyleSheet(value, QStringLiteral(
        "QLabel { color: {{color.text.primary}}; font-size: 11px; }"));
    grid->addWidget(key, row, 0);
    grid->addWidget(value, row, 1);
    return value;
}

void SatelliteApplet::setFolder(const QString& folder)
{
    m_folder = folder;
}

void SatelliteApplet::setElements(const SatelliteLocal::ElementFile& elements, const QVector<SatListEntry>& list)
{
    m_folder.clear();
    m_local.setList(list);
    m_local.setElements(elements);
}

void SatelliteApplet::setRadioPosition(bool valid, double latDeg, double lonDeg)
{
    std::optional<satcore::Station> station;
    if (valid && std::abs(latDeg) <= 90.0 && std::abs(lonDeg) <= 180.0 && (latDeg != 0.0 || lonDeg != 0.0)) {
        station = satcore::Station{latDeg, lonDeg, 0.0};
    }
    const bool changed = station.has_value() != m_radioStation.has_value()
        || (station && (std::abs(station->latDeg - m_radioStation->latDeg) > 1.0e-3
                        || std::abs(station->lonDeg - m_radioStation->lonDeg) > 1.0e-3));
    if (!changed) {
        return;     // a fix that wanders by metres does not move a pass
    }
    m_radioStation = station;
    applyStation();
    if (isVisible()) {
        refresh(QDateTime::currentDateTimeUtc());
    }
}

void SatelliteApplet::applyStation()
{
    m_local.setStation(m_radioStation ? m_radioStation : SatelliteLocal::parseStation(m_typedStation));
    m_stationSource->setText(m_radioStation
        ? tr("Using the radio's GPS position. The position typed here is used when the radio has no fix.")
        : QString());
    m_stationSource->setVisible(m_radioStation.has_value());
}

void SatelliteApplet::showSettings(bool show)
{
    m_settingsRow->setVisible(show);
    if (show && !m_radioStation && !SatelliteLocal::parseStation(m_typedStation)) {
        m_stationEdit->setFocus();
    }
}

void SatelliteApplet::showEvent(QShowEvent* event)
{
    CanonApplet::showEvent(event);
    m_tick.start();
    const QDateTime now = QDateTime::currentDateTimeUtc();
    if (event->spontaneous() && m_workedOutAt.isValid()) {
        onTick(now);    // back from minimised: the files need no reading again
        return;
    }
    start(now);
}

void SatelliteApplet::hideEvent(QHideEvent* event)
{
    m_tick.stop();      // a hidden applet works nothing out and fetches nothing
    CanonApplet::hideEvent(event);
}

void SatelliteApplet::start(const QDateTime& now)
{
    if (!m_folder.isEmpty()) {
        m_store.setFolder(m_folder);
        m_store.load();
        QString listError;
        m_local.setList(m_store.list(&listError));
        m_local.setElements(m_store.elements());
        if (!listError.isEmpty() && listError != m_listError) {
            qCWarning(lcDevices).noquote() << "SAT applet: your satellites.json was not used:" << listError;
        }
        m_listError = listError;
        m_store.refreshIfDue(now);
        m_fetchCheckedAt = now;
    }
    applyStation();
    refresh(now);
}

void SatelliteApplet::setListError(const QString& error)
{
    m_listError = error;
    updateDisplay(QDateTime::currentDateTimeUtc());
}

void SatelliteApplet::refresh(const QDateTime& now)
{
    m_workedOutAt = now;
    m_problem = m_local.notReady();
    m_refusedHosts = m_store.refusedHosts();    // files: read here, not on every tick
    if (m_problem.isEmpty()) {
        applyList(m_local.passes(now, kHorizonDeg), now);
        return;
    }
    m_list.reset();
    updateDisplay(now);
}

void SatelliteApplet::applyList(const SatPassList& list, const QDateTime& now)
{
    m_list = list;
    m_problem.clear();
    updateDisplay(now);
}

void SatelliteApplet::acceptStation()
{
    const QString text = m_stationEdit->text().trimmed();
    if (text == m_typedStation) {
        if (!m_stationProblem.isEmpty()) {
            m_stationProblem.clear();   // put back as it was
            updateDisplay(QDateTime::currentDateTimeUtc());
        }
        return;
    }
    if (!text.isEmpty() && !SatelliteLocal::parseStation(text)) {
        // Kept until the box holds something usable: a refresh must not wipe it.
        m_stationProblem = tr("That is not a locator or a latitude, longitude");
        updateDisplay(QDateTime::currentDateTimeUtc());
        return;
    }
    m_stationProblem.clear();
    m_typedStation = text;
    SatelliteSettings::setStation(text);
    applyStation();
    refresh(QDateTime::currentDateTimeUtc());
}

void SatelliteApplet::onTick(const QDateTime& now)
{
    if (!m_folder.isEmpty() && due(m_fetchCheckedAt, now, kFetchCheckS)) {
        m_fetchCheckedAt = now;
        m_store.refreshIfDue(now);
    }
    if (due(m_workedOutAt, now, kRefreshS)) {
        refresh(now);
        return;     // it has redrawn
    }
    updateDisplay(now);
}

bool SatelliteApplet::due(const QDateTime& last, const QDateTime& now, int seconds)
{
    if (!last.isValid()) {
        return true;
    }
    const qint64 since = last.secsTo(now);
    return since >= seconds || since < 0;
}

void SatelliteApplet::selectPass(int index)
{
    // The first box means "whichever is next", so it keeps following.
    m_chosen = index == 0 ? std::nullopt : std::optional<PassId>(m_boxPasses[index]);
    updateDisplay(QDateTime::currentDateTimeUtc());
}

void SatelliteApplet::updateDisplay(const QDateTime& now)
{
    const int boxes = static_cast<int>(m_passButtons.size());
    const auto passes = m_list ? SatelliteLocal::passesFrom(*m_list, now, boxes) : QVector<SatPass>{};
    const SatPass* shown = passes.isEmpty() ? nullptr : &passes.first();
    if (m_chosen && shown) {
        const SatPass* chosen = nullptr;
        for (const SatPass& pass : passes) {
            if (pass.key == m_chosen->key && pass.aos < m_chosen->los && m_chosen->aos < pass.los) {
                chosen = &pass;
            }
        }
        if (chosen) {
            shown = chosen;
            m_chosen = PassId{chosen->key, chosen->aos, chosen->los};
        } else {
            m_chosen.reset();   // the chosen pass is over
        }
    }
    const bool up = shown && SatelliteLocal::isUp(*shown, now);

    for (int i = 0; i < boxes; ++i) {
        QPushButton* box = m_passButtons[i];
        box->setVisible(i < passes.size());
        if (i >= passes.size()) {
            continue;
        }
        const SatPass& pass = passes.at(i);
        m_boxPasses[i] = PassId{pass.key, pass.aos, pass.los};
        const bool chosen = &pass == shown;
        const QString rises = QLocale().toString(pass.aos.toLocalTime(), QStringLiteral("HH:mm"));
        const QString sets = QLocale().toString(pass.los.toLocalTime(), QStringLiteral("HH:mm"));
        const QString when = SatelliteLocal::isUp(pass, now) ? tr("Up now") : rises;
        QFont boxFont = box->font();
        boxFont.setBold(chosen);
        QString name = QFontMetrics(boxFont).elidedText(pass.name, Qt::ElideRight, box->width() - 8);
        name.replace(QLatin1Char('&'), QLatin1String("&&"));
        // The mark says which pass is shown above, without relying on colour.
        const QString text = name + QLatin1Char('\n') + (chosen ? tr("● %1").arg(when) : when);
        if (box->text() != text) {
            box->setText(text);
        }
        QString about = tr("%1: rises %2, sets %3 (local time), %4° at the highest")
            .arg(pass.name, rises, sets).arg(std::lround(pass.peakEl));
        if (chosen) {
            about = tr("%1. Shown above.").arg(about);
        }
        if (box->toolTip() != about) {
            box->setToolTip(about);
            box->setAccessibleName(about);
        }
        box->setChecked(chosen);
    }

    m_passArea->setVisible(shown != nullptr);
    if (shown) {
        m_name->setText(shown->name);
        m_countdown->setText(up ? tr("Sets in %1").arg(duration(now.msecsTo(shown->los)))
                                : tr("Rises in %1").arg(duration(now.msecsTo(shown->aos))));
        const auto position = up ? SatelliteLocal::positionAt(*shown, now) : std::nullopt;
        m_sky->setPass(shown->track, position);
        QString direction;
        if (position) {
            direction = tr("%1° %2, %3° up").arg(std::lround(position->x()) % 360)
                .arg(compass(position->x())).arg(std::lround(position->y()));
        } else {
            direction = tr("%1 to %2").arg(compass(shown->aosAz), compass(shown->losAz));
        }
        m_position->setText(direction);
        const QString peak = tr("%1° in the %2").arg(std::lround(shown->peakEl)).arg(compass(shown->peakAz));
        m_peak->setText(peak);
        // The plot is a picture: say in words what it shows.
        const QString described = tr("%1: %2, highest %3").arg(shown->name, direction, peak);
        if (m_sky->accessibleDescription() != described) {
            m_sky->setAccessibleDescription(described);
        }
        m_down->setText(frequency(shown->downlinkMhz, shown->downMode));
        m_up->setText(frequency(shown->uplinkMhz, shown->upMode));
        m_note->setText(shown->note);
        m_note->setVisible(!shown->note.isEmpty());
    }

    // What comes after the three boxes.
    QStringList later;
    if (m_list) {
        const auto all = SatelliteLocal::passesFrom(*m_list, now, static_cast<int>(m_list->passes.size()));
        const QDateTime until = now.addSecs(kLaterHours * 3600);
        int more = 0;
        for (int i = boxes; i < all.size(); ++i) {
            const SatPass& pass = all.at(i);
            if (pass.aos >= until) {
                break;
            }
            if (pass.peakEl < m_minElevation) {
                continue;
            }
            if (later.size() >= kLaterLines) {
                ++more;
                continue;
            }
            later << tr("%1  %2, %3° %4")
                .arg(QLocale().toString(pass.aos.toLocalTime(), QStringLiteral("HH:mm")), pass.name)
                .arg(std::lround(pass.peakEl)).arg(pass.downMode).trimmed();
        }
        if (more > 0) {
            later << tr("and %n more", nullptr, more);
        }
        if (!later.isEmpty()) {
            later.prepend(tr("Later, in the next %n hours (local time):", nullptr, kLaterHours));
        }
    }
    const QString laterText = later.join(QLatin1Char('\n'));
    if (m_later->text() != laterText) {
        m_later->setText(laterText);
    }
    m_later->setVisible(!laterText.isEmpty());

    // The first few by the name the boxes use, the rest counted.
    const auto named = [this](const QStringList& keys) {
        QStringList names;
        for (const QString& key : keys.mid(0, kOutOfDateNames)) {
            names << m_local.displayName(key);
        }
        if (keys.size() > names.size()) {
            names << tr("%n more", nullptr, static_cast<int>(keys.size() - names.size()));
        }
        return names.join(QStringLiteral(", "));
    };
    QStringList lines;
    if (!m_stationProblem.isEmpty()) {
        lines << m_stationProblem;
    }
    if (!m_problem.isEmpty()) {
        // How the fetch stands, when that is why there is nothing to show.
        QString fetch;
        if (m_store.busy()) {
            fetch = tr("Fetching orbit elements");
        } else if (!m_store.lastError().isEmpty() && m_local.newestEpoch().isNull()) {
            fetch = m_store.lastError();
        }
        if (!m_radioStation && !SatelliteLocal::parseStation(m_typedStation)) {
            // A position is needed whatever the fetch does: a failed fetch
            // must not hide the request for one.
            lines << m_problem;
            if (!fetch.isEmpty()) {
                lines << fetch;
            }
        } else {
            lines << (fetch.isEmpty() ? m_problem : fetch);
        }
    } else if (m_list && !m_list->outOfDate.isEmpty() && !m_list->newestEpoch.isValid()) {
        // Every satellite's elements are too old (or dated ahead of the
        // clock) to give a pass or a frequency that could be trusted. With
        // some of them usable, an empty list is only "no passes".
        QString text = tr("Orbit data is out of date, so no passes are shown.");
        if (m_refusedHosts.isEmpty()) {     // a source that refused is not asked again
            text += QLatin1Char(' ') + tr("It is fetched again when there is a connection.");
        }
        lines << text;
    } else if (!shown) {
        lines << tr("No passes to show");
    } else if (m_list && m_list->newestEpoch.isValid() && m_list->newestEpoch.daysTo(now) >= 7) {
        lines << tr("Orbit data is %1 days old").arg(m_list->newestEpoch.daysTo(now));
    }
    if (m_problem.isEmpty()) {
        // Satellites missing from the list above are named, so that one that
        // is simply not there is not taken for "no pass today".
        if (m_list && !m_list->outOfDate.isEmpty() && m_list->newestEpoch.isValid()) {
            lines << tr("Not shown, orbit data out of date: %1").arg(named(m_list->outOfDate));
        }
        if (!m_local.withoutOrbit().isEmpty()) {
            lines << tr("Not shown, no orbit data: %1").arg(named(m_local.withoutOrbit()));
        }
        if (m_local.overLimit() > 0) {
            lines << tr("Only the first %1 satellites in the list are used").arg(SatelliteLocal::kMaxSatellites);
        }
    }
    if (!m_listError.isEmpty()) {
        lines << tr("Your satellites.json was not used: %1").arg(m_listError);
    }
    for (const QString& host : m_refusedHosts) {
        lines << tr("%1 refused the request for orbit data, so it is not asked again. "
                    "The user guide says how to ask once more.").arg(host);
    }
    const QString status = lines.join(QLatin1Char('\n'));
    if (m_status->text() != status) {
        m_status->setText(status);
    }
    m_status->setVisible(!status.isEmpty());
}

} // namespace AetherSDR
