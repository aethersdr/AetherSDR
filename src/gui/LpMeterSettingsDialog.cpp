#include "LpMeterSettingsDialog.h"

#include "CanonIndicators.h"
#include "FramelessResizer.h"
#include "GeniusSetup.h"
#include "LpMeterApplet.h"
#include "ModemChrome.h"
#include "core/AppSettings.h"
#include "core/LpMeterConnection.h"
#include "core/ThemeManager.h"

#include <QButtonGroup>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

using Setting = LpMeterConnection::Setting;

constexpr const char* kSpinRules = R"(
QSpinBox {
    color: {{color.canon.ink}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.line}};
    border-radius: 6px;
    padding: 5px 10px;
}
)";

// The applet's own settings object; what belongs to the connection is under
// PeripheralSettings, which saves on every write.
const QString kSettingsKey = QStringLiteral("LpMeterApplet");
const QString kWindowField = QStringLiteral("SettingsWindow");

QJsonObject appletSettings()
{
    return QJsonDocument::fromJson(AppSettings::instance().value(kSettingsKey).toString().toUtf8()).object();
}

QString windowGeometry()
{
    return appletSettings().value(kWindowField).toString();
}

void setWindowGeometry(const QString& geometry)
{
    QJsonObject o = appletSettings();
    o.insert(kWindowField, geometry);
    AppSettings::instance().setValue(kSettingsKey,
                                     QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
}

} // namespace

void LpMeterSettingsDialog::open(LpMeterConnection* connection, LpMeterApplet* applet, QWidget* owner)
{
    auto* window = owner->findChild<LpMeterSettingsDialog*>(QString(), Qt::FindDirectChildrenOnly);
    if (!window) {
        window = new LpMeterSettingsDialog(connection, applet, owner);
    }
    window->showAndActivate();
}

LpMeterSettingsDialog::LpMeterSettingsDialog(LpMeterConnection* connection, LpMeterApplet* applet,
                                             QWidget* parent)
    : CanonWindow(tr("LP-100A Settings"), parent)
    , m_connection(connection)
    , m_applet(applet)
{
    setObjectName(QStringLiteral("lpMeterSettingsDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);
    setReturnClicksDefault(false);
    setGeometryStore(&windowGeometry, &setWindowGeometry);
    theme::setContainer(this, QStringLiteral("canon/lpMeterSettings"));
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] {
        return GeniusSetup::styleSheet() + QString::fromLatin1(kSpinRules) + canonSpinArrowRules();
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(8);
    root->addWidget(makeCanonHeader(tr("LP-100A Settings")));

    const auto choices = [&](const QString& title, const QString& id, Setting setting,
                             const QStringList& names, const QStringList& about) {
        auto* box = new QGroupBox(title);
        auto* row = new QHBoxLayout(box);
        row->setSpacing(18);
        auto* group = new QButtonGroup(box);
        for (int i = 0; i < names.size(); ++i) {
            auto* button = new QRadioButton(names.at(i));
            button->setObjectName(id + QString::number(i));
            button->setAccessibleName(tr("%1: %2").arg(title, names.at(i)));
            button->setToolTip(about.value(i));
            button->setAccessibleDescription(about.value(i));
            group->addButton(button, i);
            row->addWidget(button);
        }
        row->addStretch(1);
        connect(group, &QButtonGroup::idClicked, this, [this, setting](int value) {
            m_failed = false;
            if (m_connection) {
                m_connection->changeSetting(setting, value);
            }
            refresh();   // back to what the meter reports
        });
        root->addWidget(box);
        return group;
    };
    // In the order the meter numbers them.
    m_power = choices(tr("Power reading"), QStringLiteral("lpMeterPower"), Setting::PowerReading,
                      {tr("Average"), tr("Peak"), tr("Fast (Tune)")},
                      {tr("Averaged power, for steady signals"),
                       tr("The highest peak, held for the time set on the meter"),
                       tr("Peaks held for a quarter second, for a bar that moves with your voice")});
    QStringList alarms;
    for (int i = 0; i < LpMeter::kAlarmSetPointCount; ++i) {
        alarms << LpMeter::alarmSetPointName(i);
    }
    m_alarm = choices(tr("SWR alarm"), QStringLiteral("lpMeterAlarm"), Setting::SwrAlarm, alarms, {});
    m_alarm->button(LpMeter::kAlarmSetPointCount - 1)->setToolTip(tr("The value set on the meter itself"));

    auto* screenBox = new QGroupBox(tr("Meter screen"));
    auto* screenRow = new QHBoxLayout(screenBox);
    m_screen = new QPushButton(tr("Next screen"));
    m_screen->setObjectName(QStringLiteral("lpMeterNextScreen"));
    m_screen->setToolTip(tr("Same as the meter's Mode button. The meter doesn't report which screen it shows."));
    m_screen->setAccessibleDescription(m_screen->toolTip());
    screenRow->addWidget(m_screen);
    screenRow->addSpacing(8);
    auto* screens = new QLabel(tr("Normal, Vector, dBm, Field Strength, Peak-to-Average"));
    screens->setWordWrap(true);
    screenRow->addWidget(screens, 1);
    root->addWidget(screenBox);
    connect(m_screen, &QPushButton::clicked, this, [this] {
        m_failed = false;
        if (m_connection) {
            m_connection->showNextScreen();
        }
        refresh();
    });

    auto* scaleBox = new QGroupBox(tr("Power gauge full scale"));
    scaleBox->setToolTip(tr("Match these to the ranges set on the meter. It doesn't report them."));
    auto* scaleRow = new QHBoxLayout(scaleBox);
    for (const int range : {2, 1, 0}) {
        auto* name = new QLabel(LpMeter::powerRangeName(range));
        auto* spin = new QSpinBox;
        spin->setObjectName(QStringLiteral("lpMeterScale%1").arg(range));
        spin->setRange(1, 10000);
        spin->setSuffix(tr(" W"));
        spin->setKeyboardTracking(false);
        spin->setAccessibleName(tr("Full scale, %1 range").arg(name->text()));
        spin->setAccessibleDescription(scaleBox->toolTip());
        name->setBuddy(spin);
        scaleRow->addWidget(name);
        scaleRow->addWidget(spin, 1);
        m_scales[std::size_t(range)] = spin;
        connect(spin, &QSpinBox::valueChanged, this, [this, range](int watts) {
            if (!m_applet) {
                return;
            }
            LpMeter::RangeCeilings c = m_applet->ceilings();
            (range == 0 ? c.highW : range == 1 ? c.midW : c.lowW) = watts;
            m_applet->chooseCeilings(c, range);
        });
    }
    auto* reset = new QPushButton(tr("Reset"));
    reset->setObjectName(QStringLiteral("lpMeterScaleReset"));
    reset->setAccessibleName(tr("Reset the full scales"));
    connect(reset, &QPushButton::clicked, this, [this] {
        if (m_applet) {
            m_applet->chooseCeilings({}, -1);
            refreshScales();
        }
    });
    scaleRow->addWidget(reset);
    root->addWidget(scaleBox);

    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("lpMeterSettingsStatus"));
    m_status->setTextFormat(Qt::PlainText);
    root->addWidget(m_status);
    root->addStretch(1);
    ModemChrome::insetSpinText(bodyWidget(), 11);

    if (m_connection) {
        connect(m_connection, &LpMeterConnection::readingUpdated, this, &LpMeterSettingsDialog::refresh);
        connect(m_connection, &LpMeterConnection::dataFlowingChanged, this, &LpMeterSettingsDialog::refresh);
        connect(m_connection, &LpMeterConnection::disconnected, this, &LpMeterSettingsDialog::refresh);
        connect(m_connection, &LpMeterConnection::settingNotChanged, this, [this] {
            m_failed = true;
            refresh();
        });
    }
    refreshScales();
    refresh();
    setMinimumWidth(460);
    resize(580, sizeHint().height());
}

void LpMeterSettingsDialog::refreshScales()
{
    if (!m_applet) {
        return;
    }
    for (std::size_t range = 0; range < m_scales.size(); ++range) {
        const QSignalBlocker blocker(m_scales[range]);
        m_scales[range]->setValue(qRound(m_applet->ceilings().forRange(int(range))));
    }
}

void LpMeterSettingsDialog::refresh()
{
    const bool live = m_connection && m_connection->isDataFlowing();
    const LpMeter::Reading reading = live ? m_connection->lastReading() : LpMeter::Reading{};
    const bool carrier = live && m_connection->seesPower();
    const auto mark = [live](QButtonGroup* group, int value) {
        // A group that must have one checked cannot show that nothing is known.
        QAbstractButton* const wanted = live ? group->button(value) : nullptr;
        if (group->checkedButton() == wanted) {
            return;
        }
        group->setExclusive(false);
        for (QAbstractButton* b : group->buttons()) {
            b->setChecked(b == wanted);
        }
        group->setExclusive(true);
    };
    const auto enable = [](QButtonGroup* group, bool on) {
        for (QAbstractButton* b : group->buttons()) {
            b->setEnabled(on);
        }
    };
    mark(m_power, reading.peakHoldMode);
    mark(m_alarm, reading.alarmSetPoint);
    enable(m_power, live);
    // On its way to another set point the meter passes through Off.
    enable(m_alarm, live && !carrier);
    m_screen->setEnabled(live);

    const bool changing = live && m_connection->isChangingSetting();
    const QString text = !live ? tr("No readings from the meter")
        : changing             ? tr("Changing…")
        : m_failed             ? tr("The meter didn't change. Try again.")
        : carrier              ? tr("The SWR alarm can't be changed while you transmit")
                               : QString();
    if (m_status->text() != text) {
        m_status->setText(text);
    }
}

} // namespace AetherSDR
