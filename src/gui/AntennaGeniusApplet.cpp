#include "AntennaGeniusApplet.h"
#include "CanonIndicators.h"
#include "PeripheralConnectionSource.h"
#include "core/PeripheralSettings.h"
#include "core/ThemeManager.h"
#include "models/AntennaGeniusModel.h"

#include <QAccessible>
#include <QActionGroup>
#include <QCheckBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QSet>
#include <QSignalBlocker>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {

constexpr int kSelectionRefusalMessageMs = 2500;
constexpr int kRowHeight = 28;
constexpr int kSplitHalfWidth = 26;                    // an RX or TX half
constexpr int kPortButtonWidth = 2 * kSplitHalfWidth;  // A or B: Split keeps the width

// Port A is green and Port B blue, as in 4O3A's own utility.
QString portTribe(int portId)
{
    return portId == 1 ? QStringLiteral("success") : QStringLiteral("accent");
}

QString fillToken(int portId)
{
    return QStringLiteral("color.toggle.%1.background.checked").arg(portTribe(portId));
}

// The text token to use on a port's fill. The accent tribe's own is a blue on
// blue; which neutral reads best on it differs between light and dark themes.
QString onFillToken(const QWidget* widget, int portId)
{
    if (portId == 1) return QStringLiteral("color.toggle.success.foreground.checked");
    const auto luminance = [widget](const QString& token) {
        const auto linear = [](double c) {
            return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
        };
        const QColor c = ThemeManager::instance().color(widget, token);
        return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF())
            + 0.0722 * linear(c.blueF());
    };
    const double fill = luminance(fillToken(portId));
    const auto contrast = [&](const QString& token) {
        const double text = luminance(token);
        return (std::max(text, fill) + 0.05) / (std::min(text, fill) + 0.05);
    };
    const QString ink = QStringLiteral("color.canon.ink");
    const QString paper = QStringLiteral("color.background.0");
    return contrast(ink) >= contrast(paper) ? ink : paper;
}

QString statusStyle(const char* token)
{
    return QStringLiteral("QLabel { color: {{%1}}; font-size: 10px; }")
        .arg(QLatin1String(token));
}

bool hasBands(const AgAntennaInfo& antenna)
{
    return (antenna.txBandMask | antenna.rxBandMask) != 0;
}

// Bit 0 is the device's "no band", and is all a new device permits.
bool hasUsableBand(const AgAntennaInfo& antenna)
{
    return ((antenna.txBandMask | antenna.rxBandMask) & ~1U) != 0;
}

// Restyling costs a repolish, and every port status refreshes every row.
void applyStyleIfChanged(QWidget* widget, const QString& style)
{
    if (widget->property("agStyle").toString() == style) return;
    widget->setProperty("agStyle", style);
    ThemeManager::instance().applyStyleSheet(widget, style);
}

} // namespace

// An A or B button, or its RX or TX half. The dot is about transmit: hollow
// when the antenna may transmit on the port's band, filled when it is the
// port's transmit antenna, absent otherwise.
class AgPortButton final : public QPushButton {
public:
    enum class Dot { None, Hollow, Filled };

    using QPushButton::QPushButton;

    // `checkedToken` colours the dot while the button is filled.
    void setDot(Dot dot, const QString& checkedToken)
    {
        if (m_dot == dot && m_checkedToken == checkedToken) return;
        m_dot = dot;
        m_checkedToken = checkedToken;
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QPushButton::paintEvent(event);
        if (m_dot == Dot::None) return;
        const QColor color = ThemeManager::instance().color(this, isChecked()
            ? m_checkedToken
            : isEnabled() ? QStringLiteral("color.accent.danger")
                          : QStringLiteral("color.toggle.foreground.disabled"));
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(color, 1.2));
        painter.setBrush(m_dot == Dot::Filled ? QBrush(color) : QBrush(Qt::NoBrush));
        painter.drawEllipse(QPointF(width() / 2.0, height() - 6.5), 2.4, 2.4);
    }

private:
    Dot m_dot{Dot::None};
    QString m_checkedToken;
};

// The antenna's name between the port buttons, shortened to fit.
class AgAntennaLabel final : public QLabel {
public:
    explicit AgAntennaLabel(const QString& name) : m_name(name)
    {
        setAlignment(Qt::AlignCenter);
        setMinimumWidth(0);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setAccessibleName(name);
        setText(name);
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        setText(fontMetrics().elidedText(m_name, Qt::ElideRight, contentsRect().width() - 6));
    }

private:
    QString m_name;
};

// ── AntennaGeniusApplet ─────────────────────────────────────────────────────

AntennaGeniusApplet::AntennaGeniusApplet(QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/antgen"));
    hide();
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setMaximumWidth(260);
    buildUI();
}

void AntennaGeniusApplet::buildUI()
{
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(4, 4, 4, 2);
    vbox->setSpacing(4);

    // One tile per port: what it follows (click to choose) over its band.
    auto* header = new QHBoxLayout;
    header->setSpacing(2);
    for (int portId = 1; portId <= 2; ++portId) {
        PortUi& ui = port(portId);
        const QString name = portId == 1 ? tr("Port A") : tr("Port B");
        ui.header = new QWidget;
        ui.header->setObjectName(portId == 1 ? QStringLiteral("agPortAHeader")
                                             : QStringLiteral("agPortBHeader"));
        ui.header->setAccessibleName(tr("Antenna Genius %1").arg(name));
        auto* column = new QVBoxLayout(ui.header);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(2);

        ui.autoButton = new QPushButton(tr("AUTO"));
        ui.autoButton->setAccessibleName(tr("%1 band source").arg(name));
        ui.autoButton->setObjectName(portId == 1 ? QStringLiteral("agPort1Source")
                                                 : QStringLiteral("agPort2Source"));
        ui.autoButton->setCheckable(true); // filled while detection is on
        ui.autoButton->setFixedHeight(kRowHeight);
        ui.autoButton->setMinimumWidth(0);
        ui.autoButton->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        column->addWidget(ui.autoButton);

        ui.bandButton = new QPushButton(QStringLiteral("—"));
        ui.bandButton->setObjectName(portId == 1 ? QStringLiteral("agPort1Band")
                                                 : QStringLiteral("agPort2Band"));
        ui.bandButton->setAccessibleName(tr("%1 band").arg(name));
        ui.bandButton->setFixedHeight(kRowHeight);
        ui.bandButton->setMinimumWidth(0);
        ui.bandButton->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        column->addWidget(ui.bandButton);
        header->addWidget(ui.header, 1);

        connect(ui.bandButton, &QPushButton::clicked, this, [this, portId]() { showBandMenu(portId); });
        connect(ui.autoButton, &QPushButton::clicked, this, [this, portId]() {
            // Only the device's own report changes how the button looks.
            updatePortDisplay(portId, false);
            showSourceMenu(portId);
        });
    }
    vbox->addLayout(header);

    // One row per antenna: [A] name [B].
    auto* rows = new QWidget;
    m_rows = new QGridLayout(rows);
    m_rows->setContentsMargins(0, 0, 0, 0);
    m_rows->setHorizontalSpacing(2);
    m_rows->setVerticalSpacing(2);
    m_rows->setColumnStretch(1, 1);
    vbox->addWidget(rows);

    // Only shown for something the operator has to know.
    m_statusLabel = new QLabel;
    m_statusLabel->setObjectName(QStringLiteral("agConnectionStatus"));
    m_statusLabel->setAccessibleName(tr("Antenna Genius status"));
    m_statusLabel->setAlignment(Qt::AlignCenter);
    m_statusLabel->setWordWrap(true);
    vbox->addWidget(m_statusLabel);

    auto* footer = new QHBoxLayout;
    m_splitRxTxCheck = new QCheckBox(tr("Split RX/TX"));
    m_splitRxTxCheck->setObjectName(QStringLiteral("agSplitRxTxMode"));
    applyCanonSheet(m_splitRxTxCheck, [] {
        return QStringLiteral("QCheckBox { color: {{color.canon.inkSoft}}; font-size: 11px; }")
            + canonIndicatorRules();
    });
    footer->addWidget(m_splitRxTxCheck);
    footer->addStretch(1);
    vbox->addLayout(footer);

    connect(m_splitRxTxCheck, &QCheckBox::toggled, this, [this](bool split) {
        if (m_model)
            m_model->setSplitRxTxMode(split);
        applyAntennaSelectionMode();
        updatePortDisplay(1);
        updatePortDisplay(2);
    });

    setConnectionSource(false);
    showOffline();
    refreshPortHeader(1);
    refreshPortHeader(2);
}

void AntennaGeniusApplet::showOffline()
{
    setConnectionStatus(tr("Not connected. Connect it in Radio Setup, on the Peripherals page."),
                        "color.text.label");
}

void AntennaGeniusApplet::showConnected(bool announce)
{
    if (!m_initializationWarning.isEmpty()) {
        setConnectionStatus(m_initializationWarning, "color.accent.warning", announce);
        return;
    }
    const auto antennas = m_model->antennas();
    if (!antennas.isEmpty() && std::none_of(antennas.cbegin(), antennas.cend(), hasUsableBand)) {
        setConnectionStatus(tr("No antenna has any bands. Set them with the gear above."),
                            "color.accent.warning", announce);
        return;
    }
    // Spoken, not shown: the title bar light already says it.
    setConnectionStatus(tr("Connected — %1 v%2")
        .arg(m_model->connectedDevice().name, m_model->connectedDevice().version),
        nullptr, announce);
}

void AntennaGeniusApplet::setConnectionSource(bool connected)
{
    using PeripheralConnectionSource::Source;
    m_source = connected ? Source::Direct : Source::Offline;
    // Also when the source is the same: connectionLost() may have changed.
    emit connectionSourceChanged();
}

bool AntennaGeniusApplet::connectionLost() const
{
    return m_source == PeripheralConnectionSource::Source::Offline
        && !(m_model && m_model->disconnectedByOperator());
}

void AntennaGeniusApplet::setConnectionStatus(const QString& text, const char* colorToken,
                                              bool announce)
{
    m_statusLabel->setVisible(colorToken != nullptr);
    if (colorToken) {
        applyStyleIfChanged(m_statusLabel, statusStyle(colorToken));
    }
    if (m_statusLabel->text() == text) {
        return;
    }
    m_statusLabel->setText(text);
    m_statusLabel->setAccessibleDescription(text);
    // A saved address can connect before discovery reveals the panel.
    if (announce
        && !AntennaGeniusModel::isShackSwitch(m_model->connectedDevice())) {
        announceStatus(text);
    }
}

void AntennaGeniusApplet::announceStatus(const QString& text)
{
    if (!text.isEmpty() && QAccessible::isActive()) {
        // From the applet: the status label is hidden while all is well.
        QAccessibleAnnouncementEvent event(this, text);
        event.setPoliteness(QAccessible::AnnouncementPoliteness::Polite);
        QAccessible::updateAccessibility(&event);
    }
}

void AntennaGeniusApplet::setModel(AntennaGeniusModel* model, Discovery discovery)
{
    if (m_model == model) return;
    m_model = model;
    if (!m_model) return;

    {
        QSignalBlocker blocker(m_splitRxTxCheck);
        m_splitRxTxCheck->setChecked(m_model->splitRxTxMode());
    }
    applyAntennaSelectionMode();

    // Connect to the first Antenna Genius discovered. A ShackSwitch is not one;
    // its own applet handles it.
    connect(m_model, &AntennaGeniusModel::deviceDiscovered, this,
            [this](const AgDeviceInfo& info) {
        if (AntennaGeniusModel::isShackSwitch(info) || m_seenSerials.contains(info.serial)) return;
        m_seenSerials.insert(info.serial);
        if (m_seenSerials.size() == 1 && m_model->mayAutoConnect(info)
            && PeripheralSettings::autoConnect(QStringLiteral("ag"))) {
            m_model->connectToDevice(info);
        }
    });

    connect(m_model, &AntennaGeniusModel::deviceLost, this,
            [this](const QString& serial) { m_seenSerials.remove(serial); });

    connect(m_model, &AntennaGeniusModel::connected, this, [this]() {
        closePortMenus();
        m_initializationWarning.clear();
        ++m_selectionRefusalGeneration;
        setConnectionSource(!AntennaGeniusModel::isShackSwitch(m_model->connectedDevice()));
        showConnected(true);
        updatePortDisplay(1);
        updatePortDisplay(2);
    });

    connect(m_model, &AntennaGeniusModel::operatorDisconnected, this,
            [this]() { setConnectionSource(false); });

    connect(m_model, &AntennaGeniusModel::pingAnswered, this, [this]() {
        if (m_source == PeripheralConnectionSource::Source::Direct) emit deviceAnswered();
    });

    // The port count arrives after the connection, from `info get` or a beacon.
    connect(m_model, &AntennaGeniusModel::deviceInfoChanged,
            this, &AntennaGeniusApplet::applyAntennaSelectionMode);

    connect(m_model, &AntennaGeniusModel::disconnected, this, [this]() {
        closePortMenus();
        m_initializationWarning.clear();
        ++m_selectionRefusalGeneration;
        setConnectionSource(false);
        showOffline();
        if (!AntennaGeniusModel::isShackSwitch(m_model->connectedDevice())) {
            announceStatus(tr("Disconnected"));
        }
        // The rows belong to the device that went away.
        clearRows();
        refreshPortHeader(1);
        refreshPortHeader(2);
    });

    connect(m_model, &AntennaGeniusModel::connectionError, this,
            [this](const QString& msg) {
        ++m_selectionRefusalGeneration;
        setConnectionSource(false);
        setConnectionStatus(tr("Error: %1").arg(msg), "color.accent.danger", true);
    });

    connect(m_model, &AntennaGeniusModel::initializationWarning, this,
            [this](const QString& msg) {
        if (!m_model->isConnected()) return;
        m_initializationWarning = msg;
        ++m_selectionRefusalGeneration;
        showConnected(!msg.isEmpty());
    });

    connect(m_model, &AntennaGeniusModel::antennaSelectionRefused, this,
            [this](const QString& msg) {
        // The ShackSwitch applet reports refusals for a ShackSwitch.
        if (!m_model->isConnected()
            || AntennaGeniusModel::isShackSwitch(m_model->connectedDevice()))
            return;
        const quint64 generation = ++m_selectionRefusalGeneration;
        setConnectionStatus(msg, "color.accent.warning");
        // Announced on every refusal, also when the message is still showing.
        announceStatus(msg);
        QTimer::singleShot(kSelectionRefusalMessageMs, this, [this, generation] {
            if (generation == m_selectionRefusalGeneration && m_model
                && m_model->isConnected()) {
                showConnected(false);
            }
        });
    });

    // The text colour on Port B's fill is chosen per theme.
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        updatePortDisplay(1);
        updatePortDisplay(2);
    });

    // Antenna list loaded → rebuild button grids.
    connect(m_model, &AntennaGeniusModel::antennasChanged,
            this, &AntennaGeniusApplet::rebuildAntennaButtons);

    // Port status updates — refresh both ports so "in use" exclusion stays in sync.
    connect(m_model, &AntennaGeniusModel::portStatusChanged,
            this, [this](int portId) {
        updatePortDisplay(1, portId == 1);
        updatePortDisplay(2, portId == 2);
    });

    // The band list can arrive after the port status, when it had to be retried.
    connect(m_model, &AntennaGeniusModel::bandsChanged, this, [this]() {
        updatePortDisplay(1);
        updatePortDisplay(2);
    });

    // Radio band changed (from frequency) → refresh button colours / permissions.
    connect(m_model, &AntennaGeniusModel::radioBandChanged, this, [this]() {
        updatePortDisplay(1, true);
        updatePortDisplay(2, true);
    });

    if (m_model->isConnected()) {
        showConnected(false);
        rebuildAntennaButtons();
    }

    // Start listening for devices.
    setConnectionSource(m_model->isConnected()
        && !AntennaGeniusModel::isShackSwitch(m_model->connectedDevice()));
    if (discovery == Discovery::Start) {
        m_model->startDiscovery();
    }
}

bool AntennaGeniusApplet::hasShortcutPort(int portId) const
{
    return !m_updatingFromModel && m_model && m_model->isConnected()
        && !AntennaGeniusModel::isShackSwitch(m_model->connectedDevice())
        && (portId == 1 || (portId == 2 && m_model->connectedDevice().radioPorts >= 2));
}

bool AntennaGeniusApplet::selectAntennaFromShortcut(int portId, int antennaId)
{
    if (!hasShortcutPort(portId)) {
        return false;
    }
    const auto& buttons = port(portId).rxButtons;
    const auto antennas = m_model->antennas();
    for (qsizetype i = 0; i < buttons.size() && i < antennas.size(); ++i) {
        if (antennas[i].id == antennaId) {
            if (buttons[i]->isChecked()) {
                return true;
            }
            if (!buttons[i]->isEnabled()) {
                return false;
            }
            buttons[i]->click();
            return true;
        }
    }
    return false;
}

bool AntennaGeniusApplet::cycleAntennaFromShortcut(int portId)
{
    if (!hasShortcutPort(portId)) {
        return false;
    }
    const auto& buttons = port(portId).rxButtons;
    const auto current = std::find_if(buttons.cbegin(), buttons.cend(),
        [](const QPushButton* button) { return button->isChecked(); });
    const auto start = current == buttons.cend() ? buttons.cbegin() : current + 1;
    const auto enabled = [](const QPushButton* button) {
        return button->isEnabled() && !button->isChecked();
    };
    auto next = std::find_if(start, buttons.cend(), enabled);
    if (next == buttons.cend()) {
        next = std::find_if(buttons.cbegin(), start, enabled);
        if (next == start) {
            return false;
        }
    }
    (*next)->click();
    return true;
}

bool AntennaGeniusApplet::toggleAutoFromShortcut(int portId)
{
    if (!hasShortcutPort(portId)) {
        return false;
    }
    const AgPortStatus status = portId == 1 ? m_model->portA() : m_model->portB();
    auto* button = port(portId).autoButton;
    if (status.transmitting || !m_model->portStatusKnown(portId) || !button || !button->isEnabled()) {
        return false;
    }
    m_model->setAutoMode(portId, !status.autoMode);
    return true;
}

QMenu* AntennaGeniusApplet::newPortMenu(QPushButton* button, const QString& objectName)
{
    auto* menu = new QMenu(button);
    menu->setObjectName(objectName);
    menu->setAccessibleName(button->accessibleName());
    menu->setAttribute(Qt::WA_DeleteOnClose);
    ThemeManager::instance().applyStyleSheet(menu, QStringLiteral(
        "QMenu { background: {{color.background.1}}; color: {{color.text.primary}}; "
        "border: 1px solid {{color.tile.keyEdge|color.toggle.border}}; }"
        "QMenu::item:selected { background: {{color.background.2}}; }"));
    return menu;
}

void AntennaGeniusApplet::closePortMenus()
{
    // A choice made for one connection must not reach the next device.
    for (PortUi& ui : m_ports) {
        for (QPushButton* button : {ui.autoButton, ui.bandButton}) {
            const auto menus = button->findChildren<QMenu*>(Qt::FindDirectChildrenOnly);
            for (QMenu* menu : menus) {
                menu->setEnabled(false);
                menu->close();
            }
        }
    }
}

void AntennaGeniusApplet::showBandMenu(int portId)
{
    if (!m_model || !m_model->isConnected()) {
        return;
    }
    const int current = (portId == 1 ? m_model->portA() : m_model->portB()).band;
    QPushButton* button = port(portId).bandButton;
    QMenu* menu = newPortMenu(button, QStringLiteral("agBandMenu"));
    auto* group = new QActionGroup(menu);
    const auto add = [&](int id) {
        QString name = m_model->bandName(id);
        name.replace(QLatin1Char('&'), QStringLiteral("&&")); // not a mnemonic
        QAction* action = menu->addAction(name);
        action->setObjectName(QStringLiteral("agBand%1").arg(id));
        action->setCheckable(true);
        action->setChecked(id == current);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, portId, id]() {
            m_model->setManualBand(portId, id);
        });
    };
    add(0); // no band, whether or not the device lists it
    const QList<AgBandInfo> bands = m_model->bands();
    for (const AgBandInfo& band : bands) {
        if (band.id != 0) {
            add(band.id);
        }
    }
    menu->popup(button->mapToGlobal(QPoint(0, button->height())));
}

void AntennaGeniusApplet::showSourceMenu(int portId)
{
    if (!m_model || !m_model->isConnected()) {
        return;
    }
    const AgPortStatus status = portId == 1 ? m_model->portA() : m_model->portB();
    QPushButton* button = port(portId).autoButton;
    QMenu* menu = newPortMenu(button, QStringLiteral("agSourceMenu"));
    menu->setToolTipsVisible(true);
    auto* group = new QActionGroup(menu);
    // With detection on, the reported source is the detected one. Off with the
    // source still AUTO, as the shortcut leaves it, none of these is in use.
    const QString current = status.autoMode ? QStringLiteral("AUTO")
        : status.source == QLatin1String("AUTO") ? QString() : status.source;
    const std::pair<QString, QString> sources[] = {
        {QStringLiteral("AUTO"), tr("The Antenna Genius detects the source")},
        {QStringLiteral("FLEX"), tr("Follow the FlexRadio chosen in AG Setup")},
        {QStringLiteral("BCD"), tr("Follow the port's BCD band data input")},
        {QStringLiteral("P2P"), tr("Follow a device connected point to point")},
        {QStringLiteral("MANUAL"), tr("Stay on the band shown")}};
    for (const auto& [source, tip] : sources) {
        QAction* action = menu->addAction(source);
        action->setObjectName(QStringLiteral("agSource%1").arg(source));
        action->setToolTip(tip);
        action->setCheckable(true);
        action->setChecked(source == current);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, portId, source]() {
            m_model->setBandSource(portId, source);
        });
    }
    menu->popup(button->mapToGlobal(QPoint(0, button->height())));
}

void AntennaGeniusApplet::clearRows()
{
    while (QLayoutItem* item = m_rows->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    m_nameLabels.clear();
    for (PortUi& ui : m_ports) {
        ui.cells.clear();
        ui.rxButtons.clear();
        ui.txButtons.clear();
    }
}

void AntennaGeniusApplet::rebuildAntennaButtons()
{
    if (!m_model) return;

    const auto antennas = m_model->antennas();
    // Don't wipe the existing rows if the model hasn't loaded the list yet —
    // that would leave the applet blank until the response arrives.
    if (antennas.isEmpty()) return;

    clearRows();

    const auto addButton = [this](const AgAntennaInfo& ant, int portId, bool transmit) {
        auto* btn = new AgPortButton;
        btn->setCheckable(true);
        btn->setFixedHeight(kRowHeight);
        const QString direction = transmit ? tr("transmit") : tr("receive");
        btn->setAccessibleName(tr("%1 %2 antenna %3")
            .arg(portId == 1 ? tr("Port A") : tr("Port B"), direction, ant.name));
        btn->setObjectName(QString("agPort%1%2Antenna%3")
            .arg(portId).arg(transmit ? QStringLiteral("Tx") : QStringLiteral("Rx"))
            .arg(ant.id));

        const int antId = ant.id;
        connect(btn, &QPushButton::clicked, this, [this, portId, antId, transmit]() {
            if (!m_model || !m_model->isConnected() || m_updatingFromModel)
                return;
            const auto ps = (portId == 1) ? m_model->portA() : m_model->portB();
            if (!m_splitRxTxCheck->isChecked()) {
                m_model->selectAntenna(portId, ps.rxAntenna == antId ? 0 : antId);
            } else {
                const int selected = transmit ? ps.txAntenna : ps.rxAntenna;
                const int next = selected == antId ? 0 : antId;
                transmit ? m_model->selectTxAntenna(portId, next)
                         : m_model->selectRxAntenna(portId, next);
            }
            updatePortDisplay(1);
            updatePortDisplay(2);
        });
        return btn;
    };

    const auto addCell = [&](const AgAntennaInfo& ant, int portId, int row, int column) {
        PortUi& ui = port(portId);
        auto* cell = new QWidget;
        auto* halves = new QHBoxLayout(cell);
        halves->setContentsMargins(0, 0, 0, 0);
        halves->setSpacing(0);
        AgPortButton* rx = addButton(ant, portId, false);
        AgPortButton* tx = addButton(ant, portId, true);
        halves->addWidget(rx);
        halves->addWidget(tx);
        ui.cells.append(cell);
        ui.rxButtons.append(rx);
        ui.txButtons.append(tx);
        m_rows->addWidget(cell, row, column);
    };

    // Created left to right, so Tab follows the row.
    for (int row = 0; row < antennas.size(); ++row) {
        const auto& ant = antennas[row];
        addCell(ant, 1, row, 0);
        auto* name = new AgAntennaLabel(ant.name);
        name->setObjectName(QStringLiteral("agAntennaName%1").arg(ant.id));
        name->setFixedHeight(kRowHeight);
        name->setToolTip(tr("Antenna %1: %2").arg(ant.id).arg(ant.name));
        m_nameLabels.append(name);
        m_rows->addWidget(name, row, 1);
        addCell(ant, 2, row, 2);
    }
    applyAntennaSelectionMode();

    // Refresh display with current port state.
    updatePortDisplay(1);
    updatePortDisplay(2);
    if (m_model->isConnected()) {
        showConnected(false);
    }
}

void AntennaGeniusApplet::applyAntennaSelectionMode()
{
    const bool split = m_splitRxTxCheck->isChecked();
    const bool twoPorts = !m_model || !m_model->isConnected()
        || m_model->connectedDevice().radioPorts >= 2;
    for (int portId = 1; portId <= 2; ++portId) {
        PortUi& ui = port(portId);
        const bool present = portId == 1 || twoPorts;
        ui.header->setVisible(present);
        for (AgPortButton* rx : ui.rxButtons) {
            rx->setText(split ? tr("RX") : portId == 1 ? tr("A") : tr("B"));
            rx->setFixedWidth(split ? kSplitHalfWidth : kPortButtonWidth);
        }
        for (AgPortButton* tx : ui.txButtons) {
            tx->setText(tr("TX"));
            tx->setFixedWidth(kSplitHalfWidth);
            tx->setVisible(split);
        }
    }
    refreshRowVisibility();
}

// An antenna with no TX or RX band is not set up, so its row is hidden, unless
// a port is on it: the operator must be able to see and clear that.
void AntennaGeniusApplet::refreshRowVisibility()
{
    if (!m_model) return;
    const auto antennas = m_model->antennas();
    const AgPortStatus a = m_model->portA();
    const AgPortStatus b = m_model->portB();
    const bool twoPorts = !port(2).header->isHidden();
    for (int i = 0; i < m_nameLabels.size() && i < antennas.size(); ++i) {
        const int id = antennas[i].id;
        const bool shown = hasBands(antennas[i])
            || a.rxAntenna == id || a.txAntenna == id
            || b.rxAntenna == id || b.txAntenna == id;
        m_nameLabels[i]->setVisible(shown);
        port(1).cells[i]->setVisible(shown);
        port(2).cells[i]->setVisible(shown && twoPorts);
    }
}

void AntennaGeniusApplet::refreshPortHeader(int portId, bool announceChanges)
{
    PortUi& ui = port(portId);
    const bool connected = m_model && m_model->isConnected();
    const AgPortStatus ps = !connected ? AgPortStatus{}
        : portId == 1 ? m_model->portA() : m_model->portB();
    const QString name = portId == 1 ? tr("Port A") : tr("Port B");

    // Effective band: AG-reported or radio-frequency-derived.
    const bool manual = connected && !ps.autoMode && ps.source == QLatin1String("MANUAL");
    const int band = connected ? m_model->effectiveBand(portId) : 0;
    const bool radioBand = band > 0 && ps.band <= 0;
    const QString bandName = connected ? m_model->bandName(band) : QStringLiteral("—");
    const bool bandChanged = ui.shownBand != bandName;
    ui.shownBand = bandName;

    QString antennaText = QStringLiteral("—");
    if (connected) {
        const QString rxName = m_model->antennaName(ps.rxAntenna);
        antennaText = ps.rxAntenna == ps.txAntenna
            ? rxName
            : tr("RX:%1  TX:%2").arg(rxName, m_model->antennaName(ps.txAntenna));
        if (ps.inhibited) {
            antennaText += QStringLiteral(" [INHIBIT]");
        }
    }
    const bool antennaChanged = ui.header->accessibleDescription() != antennaText;
    ui.header->setAccessibleDescription(antennaText);

    // The band tile carries the port's state: red on transmit, amber if blocked.
    QString bandText = QStringLiteral("%1  %2")
        .arg(portId == 1 ? tr("A") : tr("B"), bandName);
    QString bandTip = tr("%1 antenna: %2").arg(name, antennaText);
    if (radioBand) {
        bandTip += QStringLiteral(". ")
            + tr("The Antenna Genius has no band for this port, so AetherSDR uses the radio's");
    }
    QString token = QStringLiteral("color.text.primary");
    if (ps.transmitting) {
        token = QStringLiteral("color.accent.danger");
        bandText += QStringLiteral("  ") + tr("TX");
    } else if (ps.inhibited) {
        token = QStringLiteral("color.accent.warning");
        bandText += QStringLiteral("  ") + tr("INHIBIT");
        // Only bands the device reported: Port A's shown band can be inferred
        // from the radio, which says nothing about why the device inhibits.
        const int otherBand = (portId == 1 ? m_model->portB() : m_model->portA()).band;
        bandTip = ps.band > 0 && ps.band == otherBand
            ? tr("%1 cannot transmit: both ports are on %2").arg(name, bandName)
            : tr("The Antenna Genius is keeping %1 from transmitting").arg(name);
    }
    ui.bandButton->setText(bandText);
    // Only a port steered by hand has a band to choose; the tile looks the same.
    const bool choosable = manual && !m_model->bands().isEmpty();
    ui.bandButton->setEnabled(choosable);
    const QString hint = choosable ? tr("Click to choose a band.")
        : connected && !manual ? tr("To choose a band, set the band source to MANUAL.")
        : connected ? tr("The Antenna Genius has not reported its bands.") : QString();
    ui.bandButton->setToolTip(hint.isEmpty() ? bandTip : bandTip + QStringLiteral(". ") + hint);
    ui.bandButton->setAccessibleDescription(hint.isEmpty() ? bandName : bandName + QStringLiteral(". ") + hint);
    applyStyleIfChanged(ui.bandButton, QStringLiteral(
        "QPushButton { background: {{color.tile.key|color.background.1}}; "
        "border: 1px solid {{color.tile.keyEdge|color.toggle.border}}; border-radius: {{sizing.key.radius|3}}px; padding: 0px; "
        "font-size: 11px; font-weight: bold; color: {{%1}}; }"
        "QPushButton:hover:enabled { background: {{color.tile.keyHover|color.background.2}}; }").arg(token));

    // The port's band source, and whether the device detects it.
    {
        QSignalBlocker b(ui.autoButton);
        applyStyleIfChanged(ui.autoButton, QStringLiteral(
            "QPushButton { background: {{color.tile.key|color.toggle.background}}; "
            "border: 1px solid {{color.tile.keyEdge|color.toggle.border}}; border-radius: {{sizing.key.radius|3}}px; padding: 2px; "
            "font-size: 10px; font-weight: bold; color: {{color.tile.keyInk|color.toggle.foreground}}; }"
            "QPushButton:hover { background: {{color.tile.keyHover|color.background.2}}; }"
            "QPushButton:checked { background: {{%1}}; "
            "border-color: {{color.toggle.%2.border.checked}}; color: {{%3}}; }"
            "QPushButton:disabled { color: {{color.tile.off|color.toggle.foreground.disabled}}; }")
                .arg(fillToken(portId), portTribe(portId), onFillToken(this, portId)));
        ui.autoButton->setChecked(connected && ps.autoMode);
        ui.autoButton->setEnabled(connected);
        const bool named = connected && !ps.source.isEmpty()
            && ps.source != QLatin1String("AUTO") && ps.source != QLatin1String("MANUAL");
        const bool automatic = !connected || ps.autoMode;
        const bool autoOff = !automatic && ps.source == QLatin1String("AUTO");
        ui.autoButton->setText(autoOff ? tr("AUTO (off)") // as in AG Setup
            : !named ? (automatic ? tr("AUTO") : tr("MANUAL"))
            : automatic ? QStringLiteral("%1 · %2").arg(ps.source, tr("AUTO")) : ps.source);
        QString tip = !connected ? tr("Connect the Antenna Genius to change this.")
            : ps.autoMode ? tr("Band source detection is on. Click to choose a source.")
                          : tr("Band source detection is off. Click to choose a source.");
        if (named) {
            tip = tr("%1 takes its band from %2. %3").arg(name, ps.source, tip);
        }
        ui.autoButton->setToolTip(tip);
        ui.autoButton->setAccessibleDescription(tip);
    }

    if (announceChanges && connected && ui.bandButton->isVisible()
        && !AntennaGeniusModel::isShackSwitch(m_model->connectedDevice())) {
        QStringList changes;
        if (bandChanged) {
            changes.append(tr("%1 band: %2").arg(name, bandName));
        }
        if (antennaChanged) {
            changes.append(tr("%1 antenna: %2").arg(name, antennaText));
        }
        announceStatus(changes.join(QStringLiteral(". ")));
    }
}

void AntennaGeniusApplet::updatePortDisplay(int portId, bool announceChanges)
{
    if (!m_model) return;

    m_updatingFromModel = true;

    const AgPortStatus ps = (portId == 1) ? m_model->portA() : m_model->portB();
    const AgPortStatus otherPs = (portId == 1) ? m_model->portB() : m_model->portA();
    // The other port's antennas are blocked here.
    const QSet<int> otherPortAntennas{otherPs.rxAntenna, otherPs.txAntenna};
    const int band = m_model->effectiveBand(portId);
    const bool split = m_splitRxTxCheck->isChecked();
    const auto antennas = m_model->antennas();
    PortUi& ui = port(portId);

    const auto updateButtons = [&](const QList<AgPortButton*>& btns, bool transmit) {
        for (int i = 0; i < btns.size() && i < antennas.size(); ++i) {
            AgPortButton* const btn = btns[i];
            QSignalBlocker b(btn);
            const int antId = antennas[i].id;
            const QString& name = antennas[i].name;
            const bool isActive = split
                ? antId == (transmit ? ps.txAntenna : ps.rxAntenna)
                : ps.rxAntenna == antId;
            const bool canTx = m_model->canTxOnBand(antId, band);
            const bool canRx = m_model->canRxOnBand(antId, band);
            const bool permitted = split ? (transmit ? canTx : canRx) : canRx;

            // Antenna in use by the other port — disable and dim.
            const bool inUseByOther = antId > 0 && otherPortAntennas.contains(antId);
            // An active but newly disallowed antenna remains selectable so the
            // operator can clear it, while new invalid selections are blocked.
            const bool unknownBandTx = split && transmit && band <= 0;
            // Disabled without bands, so the shortcuts skip a hidden row too.
            const bool enabled = (isActive || (!inUseByOther && hasBands(antennas[i])))
                && (!split || isActive || (!unknownBandTx && (band <= 0 || permitted)));
            btn->setEnabled(enabled);
            btn->setChecked(isActive);

            const QString direction = transmit ? tr("TX") : tr("RX");
            QString tribe = portTribe(portId);
            QString tip;
            bool dimmed = false;
            if (inUseByOther) {
                dimmed = true;
                tip = tr("%1 — in use by %2")
                    .arg(name, portId == 1 ? tr("Port B") : tr("Port A"));
            } else if (band <= 0) {
                tip = unknownBandTx
                    ? tr("%1 — TX selection requires a known band").arg(name)
                    : tr("%1 — %2 antenna").arg(name, direction);
            } else if (!permitted) {
                dimmed = true;
                tip = tr("%1 — not permitted for %2 on %3")
                    .arg(name, direction, m_model->bandName(band));
            } else if (!transmit && !canTx) {
                tribe = QStringLiteral("warning");
                tip = tr("%1 — RX only on %2").arg(name, m_model->bandName(band));
            } else {
                tip = tr("%1 — %2 on %3").arg(name, direction, m_model->bandName(band));
            }
            btn->setToolTip(tip);
            btn->setAccessibleDescription(tip);

            // In Split the two buttons read as one, halved.
            const QString corners = !split ? QStringLiteral("border-radius: 3px;")
                : transmit
                ? QStringLiteral("border-top-left-radius: 0px; border-bottom-left-radius: 0px; "
                                 "border-top-right-radius: 3px; border-bottom-right-radius: 3px; "
                                 "border-left-width: 0px;")
                : QStringLiteral("border-top-left-radius: 3px; border-bottom-left-radius: 3px; "
                                 "border-top-right-radius: 0px; border-bottom-right-radius: 0px;");
            const QString checkedText = tribe == QLatin1String("warning")
                ? QStringLiteral("color.toggle.warning.foreground.checked")
                : onFillToken(this, portId);
            applyStyleIfChanged(btn, QStringLiteral(
                "QPushButton { background: {{color.tile.key|color.toggle.background}}; "
                "border: 1px solid {{color.tile.keyEdge|color.toggle.border}}; %1 padding: 0px 0px 9px 0px; "
                "font-size: %2px; font-weight: bold; color: {{%3}}; }"
                "QPushButton:hover { background: {{color.tile.keyHover|color.background.2}}; }"
                "QPushButton:disabled { color: {{color.tile.off|color.toggle.foreground.disabled}}; }"
                "QPushButton:checked { background: {{color.toggle.%4.background.checked}}; "
                "border-color: {{color.toggle.%4.border.checked}}; "
                "color: {{%5}}; }")
                    .arg(corners, split ? QStringLiteral("9") : QStringLiteral("11"),
                         dimmed ? QStringLiteral("color.toggle.foreground.disabled")
                                : QStringLiteral("color.toggle.foreground"),
                         tribe, checkedText));

            using Dot = AgPortButton::Dot;
            btn->setDot(split && !transmit ? Dot::None
                : ps.txAntenna == antId ? Dot::Filled
                : canTx && band > 0 ? Dot::Hollow : Dot::None, checkedText);
        }
    };
    updateButtons(ui.rxButtons, false);
    updateButtons(ui.txButtons, true);
    refreshPortHeader(portId, announceChanges);
    refreshAntennaNames();
    refreshRowVisibility();

    m_updatingFromModel = false;
}

// Colour each antenna's name by the port using it; red while it transmits.
void AntennaGeniusApplet::refreshAntennaNames()
{
    const auto antennas = m_model->antennas();
    const AgPortStatus a = m_model->portA();
    const AgPortStatus b = m_model->portB();
    for (int i = 0; i < m_nameLabels.size() && i < antennas.size(); ++i) {
        const int id = antennas[i].id;
        const bool onA = a.rxAntenna == id || a.txAntenna == id;
        const bool onB = b.rxAntenna == id || b.txAntenna == id;
        const bool keyed = (a.transmitting && a.txAntenna == id)
            || (b.transmitting && b.txAntenna == id);
        QString background = QStringLiteral("color.toggle.background");
        QString border = QStringLiteral("color.toggle.border");
        QString text = QStringLiteral("color.toggle.foreground");
        if (onA || onB) {
            const int portId = onA ? 1 : 2;
            background = fillToken(portId);
            border = QStringLiteral("color.toggle.%1.border.checked").arg(portTribe(portId));
            text = onFillToken(this, portId);
        }
        if (keyed) {
            background = QStringLiteral("color.toggle.background");
            border = text = QStringLiteral("color.accent.danger");
        }
        applyStyleIfChanged(m_nameLabels[i], QStringLiteral(
            "QLabel { background: {{%1}}; border: 1px solid {{%2}}; border-radius: 3px; "
            "font-size: 11px; font-weight: bold; color: {{%3}}; }")
                .arg(background, border, text));
        QStringList users;
        if (onA) users.append(tr("Port A"));
        if (onB) users.append(tr("Port B"));
        m_nameLabels[i]->setAccessibleDescription(
            users.isEmpty() ? tr("Not in use") : tr("In use by %1").arg(users.join(tr(" and "))));
    }
}

} // namespace AetherSDR
