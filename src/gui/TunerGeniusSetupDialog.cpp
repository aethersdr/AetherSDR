#include "TunerGeniusSetupDialog.h"

#include "CanonMessageBox.h"
#include "ComboStyle.h"
#include "FramelessResizer.h"
#include "GeniusSetup.h"
#include "TunerPowerRange.h"
#include "core/PeripheralAuthCodeValidation.h"
#include "core/TgxlConnection.h"
#include "core/ThemeManager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QRegularExpression>
#include <QSpinBox>
#include <QStyle>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

namespace AetherSDR {

using GeniusSetup::selectData;
using GeniusSetup::shownName;

namespace {

constexpr int kNameLength = 32;      // the protocol gives no limit; the read-back shows a cut
constexpr int kMaxBacklight = 128;
constexpr int kMaxDimMinutes = 60;   // the longest timeout seen from 4O3A's utility
constexpr int kMaxDimLevel = 100;
constexpr double kMaxMinimalSwr = 3.0;
constexpr int kReadBackDelayMs = 2000; // the tuner pairs with its radios again after a save
constexpr int kProbeIntervalMs = 8000; // an answer sooner may precede the restart
constexpr int kProbes = 8;

QString flag(bool on)
{
    return on ? QStringLiteral("1") : QStringLiteral("0");
}

bool isSet(const TunerGeniusSetupDialog::Fields& fields, const char* field)
{
    return fields.value(QLatin1String(field)) == QLatin1String("1");
}

QString portKey(const char* object, size_t index)
{
    return QStringLiteral("%1 %2").arg(QLatin1String(object)).arg(index + 1);
}

QString portName(size_t index)
{
    return index == 0 ? TunerGeniusSetupDialog::tr("Port A") : TunerGeniusSetupDialog::tr("Port B");
}

enum BandColumn { BandName, BandPlace, BandSwr, BandBypass, BandStart, BandStop, BandColumns };

QString bandName(int id)
{
    static const QStringList kNames{
        QStringLiteral("160m"), QStringLiteral("80m"), QStringLiteral("60m"), QStringLiteral("40m"),
        QStringLiteral("30m"), QStringLiteral("20m"), QStringLiteral("17m"), QStringLiteral("15m"),
        QStringLiteral("12m"), QStringLiteral("10m"), QStringLiteral("6m")};
    return id >= 1 && id <= kNames.size() ? kNames.at(id - 1)
                                          : TunerGeniusSetupDialog::tr("Band %1").arg(id);
}

// Every value of a band row is sent back with the edited one, and the row is
// addressed by its numbers, so none of them may be missing or unreadable.
bool isBandRow(const TunerGeniusSetupDialog::Fields& fields)
{
    const auto id = [&fields](const char* name) { return fields.value(QLatin1String(name)).toInt() > 0; };
    const auto number = [&fields](const char* name) {
        bool ok = false;
        const double value = fields.value(QLatin1String(name)).toDouble(&ok);
        return ok && std::isfinite(value);
    };
    const QString bypass = fields.value(QStringLiteral("bypass"));
    return id("ch") && id("id") && (!fields.contains(QStringLiteral("ant")) || id("ant"))
        && (bypass == QLatin1String("0") || bypass == QLatin1String("1"))
        && number("bypass_start") && number("bypass_stop") && number("min_swr");
}

// "0.00" is how the tuner stores a frequency that is not set.
QString shownFrequency(const QString& stored)
{
    const double value = stored.toDouble();
    return qFuzzyIsNull(value) ? QString() : QString::number(value, 'f', QLocale::FloatingPointShortest);
}

// The same CI-V address, however it is written: "5" and "05", "9a" and "9A".
bool sameCiv(const QString& a, const QString& b)
{
    bool aOk = false;
    bool bOk = false;
    const uint aValue = a.toUInt(&aOk, 16);
    const uint bValue = b.toUInt(&bOk, 16);
    return a == b || (aOk && bOk && aValue == bValue);
}

// The dim timeout is stored in seconds.
int dimMinutes(const TunerGeniusSetupDialog::Fields& setup)
{
    return qBound(1, qRound(setup.value(QStringLiteral("dimtimeout")).toInt() / 60.0), kMaxDimMinutes);
}

// Dim or enable a control; the reason also reaches a screen reader.
void setAvailable(QWidget* widget, bool available, const QString& why)
{
    widget->setEnabled(available);
    widget->setAccessibleDescription(available ? QString() : why);
    widget->setToolTip(widget->accessibleDescription());
}

} // namespace

void TunerGeniusSetupDialog::open(TgxlConnection* tuner, QWidget* owner)
{
    auto* window = owner->findChild<TunerGeniusSetupDialog*>(QString(), Qt::FindDirectChildrenOnly);
    if (!window) {
        window = new TunerGeniusSetupDialog(tuner, owner);
    }
    window->m_closeWhenDone = false; // asked for again while it waited to close
    if (!tuner->isConnected()) {
        window->m_tabs->setCurrentIndex(window->m_tabs->count() - 1); // the applet's power scale
    }
    window->showAndActivate();
}

void TunerGeniusSetupDialog::updateOpener(QPushButton* button, bool direct, bool relayed)
{
    const QString why = direct
        ? tr("Radio, band, linked device, display and network settings")
        : relayed ? tr("Applet power scale and Supply radio tune carrier, which is saved for direct use. "
                       "The tuner's own settings need a direct connection.")
                  : tr("Connect to the Tuner Genius XL to change its settings.");
    button->setEnabled(direct || relayed);
    button->setToolTip(why);
    button->setAccessibleDescription(why);
}

TunerGeniusSetupDialog::TunerGeniusSetupDialog(TgxlConnection* tuner, QWidget* parent)
    : CanonWindow(tr("Tuner Genius XL Setup"), parent)
    , m_tuner(tuner)
{
    setObjectName(QStringLiteral("tunerGeniusSetupDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);
    setReturnClicksDefault(false);
    setGeometryKey(QStringLiteral("TunerGeniusSetupGeometry"));
    theme::setContainer(this, QStringLiteral("canon/tunerGeniusSetup"));
    setMinimumSize(720, 624); // the Device page
    resize(820, 644);
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), [] {
        return GeniusSetup::styleSheet() + canonSpinArrowRules() + comboArrowRule()
             + QStringLiteral("QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled {"
                              " color: {{color.button.foreground.disabled}}; }");
    });

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(8);
    root->addWidget(makeCanonHeader(tr("Tuner Genius XL Setup")));

    m_tabs = new QTabWidget;
    m_tabs->setObjectName(QStringLiteral("tgSetupTabs"));
    m_tabs->tabBar()->setObjectName(QStringLiteral("tgSetupTabBar"));
    m_tabs->tabBar()->setAccessibleName(tr("Tuner Genius XL settings pages"));
    m_tabs->addTab(buildFlexTab(), tr("FlexRadio"));
    m_tabs->addTab(buildCatTab(), tr("CAT / CI-V"));
    m_tabs->addTab(buildLinksTab(), tr("Links"));
    m_tabs->addTab(buildBandsTab(), tr("Bands"));
    m_tabs->addTab(buildDeviceTab(), tr("Device"));
    for (int page = 0; page < m_tabs->count() - 1; ++page) {
        m_tunerParts.append(m_tabs->widget(page));
    }
    root->addWidget(m_tabs, 1);

    auto* footer = new QHBoxLayout;
    m_status = new QLabel;
    m_status->setObjectName(QStringLiteral("tgSetupStatus"));
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText); // it can name fields the tuner reported
    footer->addWidget(m_status, 1);
    m_reload = new QPushButton(tr("Reload"));
    m_reload->setObjectName(QStringLiteral("tgSetupReload"));
    m_reload->setAccessibleDescription(
        tr("Read the settings from the tuner again. Changes not applied are lost."));
    m_reload->setToolTip(m_reload->accessibleDescription());
    footer->addWidget(m_reload);
    m_apply = new QPushButton(tr("Apply"));
    m_apply->setObjectName(QStringLiteral("tgSetupApply"));
    footer->addWidget(m_apply);
    root->addLayout(footer);

    m_probe.setParent(this);
    m_probe.setObjectName(QStringLiteral("tgSetupProbe"));
    m_probe.setInterval(kProbeIntervalMs);
    connect(&m_probe, &QTimer::timeout, this, &TunerGeniusSetupDialog::probeRestart);
    connect(m_reload, &QPushButton::clicked, this, [this]() { reload(); });
    connect(m_apply, &QPushButton::clicked, this, &TunerGeniusSetupDialog::apply);

    if (m_tuner) {
        connect(m_tuner, &TgxlConnection::connected, this, [this]() {
            ++m_link;
            reload();
        });
        connect(m_tuner, &TgxlConnection::disconnected, this, &TunerGeniusSetupDialog::linkLost);
    }
    ModemChrome::insetSpinText(bodyWidget(), 8);
    m_populating = false;
    reload();
}

// ── Protocol ────────────────────────────────────────────────────────────────

QPair<QString, TunerGeniusSetupDialog::Fields>
TunerGeniusSetupDialog::parseRecord(const QString& line)
{
    const QStringList words = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.isEmpty() || words.first().contains(QLatin1Char('='))) {
        return {};
    }
    Fields fields;
    for (const QString& word : words.sliced(1)) {
        const qsizetype equals = word.indexOf(QLatin1Char('='));
        if (equals > 0) {
            fields.insert(word.left(equals), word.mid(equals + 1));
        }
    }
    QString key = words.first();
    const bool band = key == QLatin1String("band");
    if (band && !isBandRow(fields)) {
        return {};
    }
    for (const char* part : {"ch", "id", "ant"}) {
        if (band || qstrcmp(part, "ch") == 0) {
            if (const QString value = fields.take(QLatin1String(part)); !value.isEmpty()) {
                key += QLatin1Char(' ') + value;
            }
        }
    }
    return {key, fields};
}

QString TunerGeniusSetupDialog::setCommand(const QString& key, const Fields& current,
                                           const Fields& wanted)
{
    QStringList changed;
    QStringList whole;
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        const QString assignment = it.key() + QLatin1Char('=') + it.value();
        whole.append(assignment);
        if (!current.contains(it.key()) || current.value(it.key()) != it.value()) {
            changed.append(assignment);
        }
    }
    if (changed.isEmpty()) {
        return {};
    }
    // 4O3A documents the radio records with only some fields. The others are
    // sent whole, as its utility does.
    const QStringList parts = key.split(QLatin1Char(' '));
    const bool radio = parts.first() == QLatin1String("flexradio")
        || parts.first() == QLatin1String("catradio");
    QString command = parts.first() + QStringLiteral(" set");
    static const QStringList kIds{QStringLiteral(" ch="), QStringLiteral(" id="), QStringLiteral(" ant=")};
    for (qsizetype i = 1; i < parts.size() && i <= kIds.size(); ++i) {
        command += kIds.at(i - 1) + parts.at(i);
    }
    return command + QLatin1Char(' ') + (radio ? changed : whole).join(QLatin1Char(' '));
}

QString TunerGeniusSetupDialog::unsavedText()
{
    return tr("The settings are not confirmed as saved, and may be lost when the tuner is switched off. "
              "Click Apply to save them.");
}

QString TunerGeniusSetupDialog::errorText(int code)
{
    switch (code) {
    case TgxlConnection::kConfigNoReply:  return tr("no reply");
    case TgxlConnection::kConfigBadReply: return tr("unreadable reply");
    default:                              return tr("error 0x%1").arg(code, 0, 16);
    }
}

void TunerGeniusSetupDialog::reload(const QString& doneMessage)
{
    if (m_busy) {
        return;
    }
    m_probe.stop();
    if (!m_tuner || !m_tuner->isConnected()) {
        m_loaded = false;
        setStatus(tr("Connect directly to a Tuner Genius XL to see its settings. Without that, only "
                     "Applet power scale and Supply radio tune carrier can be changed. The carrier "
                     "choice is saved for direct use."), true);
        updateState();
        return;
    }
    m_busy = true;
    m_device.clear();
    m_found.clear();
    m_unread.clear();
    setStatus(tr("Reading settings…"));
    updateState();
    // `info` goes first: its reply says whether there is a Port B to read.
    readNext({{QStringLiteral("info")},
              {QStringLiteral("setup read")},
              {QStringLiteral("ifconf read")},
              {QStringLiteral("flexradio get ch=1")},
              {QStringLiteral("catradio get ch=1")},
              {QStringLiteral("ag read")},
              {QStringLiteral("pgxl get")},
              {QStringLiteral("band read"), true},
              {QStringLiteral("flexradio list"), true},
              {QStringLiteral("ag list"), true},
              {QStringLiteral("pgxl list"), true},
              {QStringLiteral("lan list"), true}},
             doneMessage);
}

void TunerGeniusSetupDialog::readNext(QList<Read> remaining, const QString& doneMessage)
{
    if (!m_busy || !m_tuner) {
        return; // the link dropped
    }
    if (remaining.isEmpty()) {
        finishReading(doneMessage);
        return;
    }
    const Read read = remaining.takeFirst();
    m_tuner->requestConfig(read.command, read.list, this,
        [this, command = read.command, remaining, doneMessage, link = m_link](
            int code, const QStringList& lines) mutable {
            if (linkChanged(link)) {
                return;
            }
            const auto [key, fields] = parseRecord(lines.value(0));
            // The record the command names: "flexradio get ch=1" -> "flexradio 1".
            const QString asked = command.section(QLatin1Char(' '), 0, 0)
                + (command.contains(QLatin1String("ch="))
                       ? QLatin1Char(' ') + command.section(QLatin1Char('='), 1) : QString());
            const QString object = command.section(QLatin1Char(' '), 0, 0);
            if (command.endsWith(QLatin1String(" list"))) {
                for (const QString& line : lines) {
                    m_found[object].append(parseRecord(line).second);
                }
            } else if (code == 0 && (object == QLatin1String("band") || object == QLatin1String("lan"))) {
                for (const QString& line : lines) {
                    const auto [rowKey, row] = parseRecord(line);
                    if (rowKey.startsWith(object + QLatin1Char(' '))) {
                        m_device.insert(rowKey, row);
                    } else {
                        code = TgxlConnection::kConfigBadReply;
                    }
                }
            } else if (code == 0 && key == asked) {
                m_device.insert(key, fields);
            } else if (code == 0) {
                code = TgxlConnection::kConfigBadReply;
            }
            if (code != 0) {
                m_unread.append(QStringLiteral("%1 (%2)").arg(command, errorText(code)));
            }
            // Only Port A works on the 1x3 model.
            if (command == QLatin1String("info")) {
                const bool twoPorts = !isSet(fields, "3way");
                if (twoPorts) {
                    remaining.append({QStringLiteral("flexradio get ch=2")});
                    remaining.append({QStringLiteral("catradio get ch=2")});
                }
                // One line for each port, and nothing after the last.
                remaining.append({QStringLiteral("lan read"), false, twoPorts ? 2 : 1});
            }
            readNext(remaining, doneMessage);
        }, read.lines);
}

QStringList TunerGeniusSetupDialog::settingsNotKept() const
{
    QStringList notKept;
    for (auto it = m_expected.cbegin(); it != m_expected.cend(); ++it) {
        if (!m_device.contains(it.key())) {
            if (m_unread.isEmpty()) { // else it is reported as unread
                notKept.append(recordName(it.key()));
            }
            continue;
        }
        const bool band = it.key().startsWith(QLatin1String("band "));
        const Fields now = m_device.value(it.key());
        for (auto field = it->cbegin(); field != it->cend(); ++field) {
            const QString value = now.value(field.key());
            const bool same = field.key() == QLatin1String("civ") ? sameCiv(value, field.value())
                : value == field.value()
                    || (band && field.key() != QLatin1String("name")
                        && qAbs(value.toDouble() - field.value().toDouble()) < 0.005);
            if (!same) {
                notKept.append(recordName(it.key()) + QLatin1Char(' ') + field.key());
            }
        }
    }
    return notKept;
}

void TunerGeniusSetupDialog::finishReading(const QString& doneMessage)
{
    m_busy = false;
    m_writing = false;
    m_loaded = true;
    m_restarting = false;
    const QString serial = m_device.value(QStringLiteral("info")).value(QStringLiteral("serial"));
    if (!serial.isEmpty() && serial != m_expectedSerial) {
        m_expected.clear(); // another tuner answered
        m_unsaved = false;
    }
    populate();
    QStringList problems;
    if (std::exchange(m_failed, false)) {
        problems.append(doneMessage);
    }
    if (const QStringList notKept = settingsNotKept(); !notKept.isEmpty()) {
        problems.append(tr("The tuner did not keep: %1.").arg(notKept.join(QStringLiteral(", "))));
    }
    const bool applied = !m_expected.isEmpty();
    const bool restarted = m_link != m_saveLink;
    if (applied && !restarted) {
        m_unrestarted = m_expected; // checked again if the restart is still to come
    }
    m_expected.clear();
    if (applied && restarted && m_restartNeeded && problems.isEmpty() && m_unread.isEmpty()) {
        m_unsaved = false; // the settings came through the restart the tuner called for
    }
    if (m_unsaved) {
        // Matching values prove only that the tuner is using them.
        problems.append(unsavedText());
    }
    if (!m_unread.isEmpty()) {
        problems.append(tr("Could not read: %1.").arg(m_unread.join(QStringLiteral(", "))));
    }
    if (!problems.isEmpty()) {
        setStatus(problems.join(QLatin1Char(' ')), true);
    } else {
        setStatus(applied ? (restarted || !m_restartNeeded
                                       ? tr("Settings saved and read back.")
                                       : tr("Settings saved and read back. The tuner has not restarted."))
                                + m_restartNote
                  : doneMessage.isEmpty() ? tr("Settings read from the tuner.") : doneMessage);
    }
    updateState();
    if (std::exchange(m_closeWhenDone, false) && problems.isEmpty()) {
        reject();
    }
}

bool TunerGeniusSetupDialog::linkChanged(quint64 link) const
{
    // A lost link answers what was outstanding first; linkLost() then reports it.
    return link != m_link || !m_busy || !m_tuner || !m_tuner->isConnected();
}

void TunerGeniusSetupDialog::linkLost()
{
    ++m_link;
    m_probe.stop();
    m_loaded = false;
    m_busy = false;
    m_failed = false;
    const bool writing = std::exchange(m_writing, false);
    m_unsaved = m_unsaved || (writing && m_sent);
    if (const Records late = std::exchange(m_unrestarted, {});
        !late.isEmpty() && !writing && m_tuner && m_tuner->isRestartExpected()) {
        m_restarting = true;
        m_expected = late;
    }
    if (!m_restarting) {
        m_expected.clear();
    }
    setStatus(m_restarting ? tr("The tuner disconnected to restart. Its settings are read again when it "
                                "reconnects.") + m_restartNote
              : writing    ? tr("Tuner disconnected. The changes were not saved.")
                           : tr("Tuner disconnected."), !m_restarting);
    updateState();
    if (std::exchange(m_closeWhenDone, false) && m_restarting) {
        reject();
    }
}

void TunerGeniusSetupDialog::reject()
{
    if (m_writing) {
        m_closeWhenDone = true;
        setStatus(tr("Applying… This window closes when it is done."));
        return;
    }
    CanonWindow::reject();
}

QString TunerGeniusSetupDialog::recordName(const QString& key) const
{
    const QStringList parts = key.split(QLatin1Char(' '));
    if (parts.first() != QLatin1String("band") || parts.size() < 3) {
        return key;
    }
    const QString place = parts.size() > 3
        ? shownName(m_device.value(key).value(QStringLiteral("name"), parts.at(3)))
        : portName(parts.at(1).toInt() - 1);
    return bandName(parts.at(2).toInt()) + QLatin1Char(' ') + place;
}

// ── Pages ───────────────────────────────────────────────────────────────────

QWidget* TunerGeniusSetupDialog::buildFlexTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    auto* hint = new QLabel(tr("The tuner follows the frequency of the radio connected to each port. Choose "
                               "the antenna connector the cable is plugged into."));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* columns = new QHBoxLayout;
    layout->addLayout(columns);
    for (size_t index = 0; index < m_ports.size(); ++index) {
        PortWidgets& port = m_ports[index];
        const QString name = portName(index);
        const auto combo = [this, &name, index](const char* id, const QString& what) {
            auto* box = new QComboBox;
            box->setObjectName(QStringLiteral("tgSetupPort%1%2").arg(index + 1).arg(QLatin1String(id)));
            box->setAccessibleName(QStringLiteral("%1 %2").arg(name, what));
            connect(box, &QComboBox::currentIndexChanged, this, [this]() { updateState(); });
            return box;
        };
        port.flexGroup = new QGroupBox(name);
        auto* form = new QFormLayout(port.flexGroup);
        port.flexActive = new QCheckBox(tr("Follow a FlexRadio"));
        port.flexActive->setObjectName(QStringLiteral("tgSetupPort%1Flex").arg(index + 1));
        port.flexActive->setAccessibleName(tr("%1 follows a FlexRadio").arg(name));
        connect(port.flexActive, &QCheckBox::toggled, this, [this]() { updateState(); });
        port.radio = combo("Radio", tr("FlexRadio"));
        port.antenna = combo("RadioAntenna", tr("radio antenna connector"));
        port.ptt = combo("Ptt", tr("PTT source"));
        form->addRow(port.flexActive);
        form->addRow(tr("FlexRadio:"), port.radio);
        form->addRow(tr("Connected to:"), port.antenna);
        form->addRow(tr("PTT source:"), port.ptt);
        columns->addWidget(port.flexGroup, 1);
    }
    auto* pttHint = new QLabel(tr("LAN is the recommended PTT source for a FlexRadio. RCA needs a cable to the "
                                  "tuner's PTT input and at least 20 ms of TX delay in the radio."));
    pttHint->setWordWrap(true);
    layout->addWidget(pttHint);
    layout->addStretch();
    return page;
}

QWidget* TunerGeniusSetupDialog::buildCatTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    auto* hint = new QLabel(tr("For a radio that is not a FlexRadio, connected to the tuner's CAT or CI-V input. "
                               "CAT and CI-V take priority over a FlexRadio on the same port."));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* columns = new QHBoxLayout;
    layout->addLayout(columns);
    for (size_t index = 0; index < m_ports.size(); ++index) {
        PortWidgets& port = m_ports[index];
        const QString name = portName(index);
        const auto combo = [this, &name, index](const char* id, const QString& what) {
            auto* box = new QComboBox;
            box->setObjectName(QStringLiteral("tgSetupPort%1%2").arg(index + 1).arg(QLatin1String(id)));
            box->setAccessibleName(QStringLiteral("%1 %2").arg(name, what));
            connect(box, &QComboBox::currentIndexChanged, this, [this]() { updateState(); });
            return box;
        };
        port.catGroup = new QGroupBox(name);
        auto* form = new QFormLayout(port.catGroup);
        port.catActive = new QCheckBox(tr("Read the frequency from CAT or CI-V"));
        port.catActive->setObjectName(QStringLiteral("tgSetupPort%1Cat").arg(index + 1));
        port.catActive->setAccessibleName(tr("%1 reads the frequency from CAT or CI-V").arg(name));
        connect(port.catActive, &QCheckBox::toggled, this, [this]() { updateState(); });
        port.type = combo("Type", tr("radio type"));
        port.baud = combo("Baud", tr("baud rate"));
        port.control = combo("Control", tr("data, parity and stop bits"));
        port.civ = new QLineEdit;
        port.civ->setObjectName(QStringLiteral("tgSetupPort%1Civ").arg(index + 1));
        port.civ->setAccessibleName(tr("%1 CI-V address, hexadecimal").arg(name));
        port.civ->setMaxLength(2);
        connect(port.civ, &QLineEdit::textChanged, this, [this]() { updateState(); });
        form->addRow(port.catActive);
        form->addRow(tr("Radio type:"), port.type);
        form->addRow(tr("Baud rate:"), port.baud);
        form->addRow(tr("Format:"), port.control);
        form->addRow(tr("CI-V address (hex):"), port.civ);
        columns->addWidget(port.catGroup, 1);
    }
    layout->addStretch();
    return page;
}

QWidget* TunerGeniusSetupDialog::buildLinksTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    const auto group = [this](const QString& title, const QString& id, const QString& text,
                              QCheckBox*& active, QComboBox*& device) {
        auto* box = new QGroupBox(title);
        auto* form = new QFormLayout(box);
        active = new QCheckBox(text);
        active->setObjectName(id + QStringLiteral("Active"));
        active->setAccessibleName(title + QStringLiteral(": ") + text);
        connect(active, &QCheckBox::toggled, this, [this]() { updateState(); });
        device = new QComboBox;
        device->setObjectName(id + QStringLiteral("Device"));
        device->setAccessibleName(tr("%1 device").arg(title));
        connect(device, &QComboBox::currentIndexChanged, this, [this]() { updateState(); });
        form->addRow(active);
        form->addRow(tr("Device:"), device);
        return box;
    };
    auto* hint = new QLabel(tr("The lists show the devices the tuner finds on its own network. An Antenna "
                               "Genius link gives each antenna its own tuning memories and band settings. "
                               "The band from a Power Genius is used only when the port has no CAT / CI-V, "
                               "BCD, pin-to-band or FlexRadio source."));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* genius = new QHBoxLayout;
    genius->addWidget(group(tr("Antenna Genius"), QStringLiteral("tgSetupAg"),
                            tr("Follow its antennas"), m_agActive, m_agDevice), 1);
    genius->addWidget(group(tr("Power Genius"), QStringLiteral("tgSetupPgxl"),
                            tr("Take the band from it"), m_pgxlActive, m_pgxlDevice), 1);
    layout->addLayout(genius);
    auto* lan = new QHBoxLayout;
    for (size_t index = 0; index < m_ports.size(); ++index) {
        PortWidgets& port = m_ports[index];
        port.lanGroup = group(tr("LAN, %1").arg(portName(index)),
                              QStringLiteral("tgSetupPort%1Lan").arg(index + 1),
                              tr("Use a LAN device"), port.lanActive, port.lanDevice);
        lan->addWidget(port.lanGroup, 1);
    }
    layout->addLayout(lan);
    layout->addStretch();
    return page;
}

QWidget* TunerGeniusSetupDialog::buildBandsTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    m_bandHint = new QLabel;
    m_bandHint->setObjectName(QStringLiteral("tgSetupBandHint"));
    m_bandHint->setWordWrap(true);
    layout->addWidget(m_bandHint);
    m_bands = new QTableWidget(0, BandColumns);
    m_bands->setObjectName(QStringLiteral("tgSetupBands"));
    m_bands->setAccessibleName(tr("Band settings"));
    m_bands->verticalHeader()->hide();
    m_bands->verticalHeader()->setDefaultSectionSize(30);
    m_bands->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    connect(m_bands, &QTableWidget::itemChanged, this, [this]() { updateState(); });
    layout->addWidget(m_bands, 1);
    return page;
}

QWidget* TunerGeniusSetupDialog::buildDeviceTab()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    m_info = new QLabel;
    m_info->setObjectName(QStringLiteral("tgSetupInfo"));
    m_info->setWordWrap(true);
    m_info->setTextFormat(Qt::PlainText); // text from the tuner
    layout->addWidget(m_info);

    const auto edit = [this](const char* id, const QString& name) {
        auto* line = new QLineEdit;
        line->setObjectName(QLatin1String(id));
        line->setAccessibleName(name);
        connect(line, &QLineEdit::textChanged, this, [this]() { updateState(); });
        return line;
    };
    const auto check = [this](const QString& id, const QString& text) {
        auto* box = new QCheckBox(text);
        box->setObjectName(id);
        connect(box, &QCheckBox::toggled, this, [this]() { updateState(); });
        return box;
    };

    auto* columns = new QHBoxLayout;
    auto* left = new QVBoxLayout;
    auto* general = new QGroupBox(tr("General"));
    auto* generalForm = new QFormLayout(general);
    m_name = edit("tgSetupName", tr("Device name"));
    m_name->setMaxLength(kNameLength);
    m_backlight = new QSpinBox;
    m_backlight->setObjectName(QStringLiteral("tgSetupBacklight"));
    m_backlight->setAccessibleName(tr("Front panel brightness, 1 to %1").arg(kMaxBacklight));
    m_backlight->setRange(1, kMaxBacklight);
    connect(m_backlight, &QSpinBox::valueChanged, this, [this]() { updateState(); });
    generalForm->addRow(tr("Name:"), m_name);
    generalForm->addRow(tr("Display brightness:"), m_backlight);
    const auto spin = [this](const char* id, const QString& name, int low, int high) {
        auto* box = new QSpinBox;
        box->setObjectName(QLatin1String(id));
        box->setAccessibleName(name);
        box->setRange(low, high);
        connect(box, &QSpinBox::valueChanged, this, [this]() { updateState(); });
        return box;
    };
    m_dimTimeout = spin("tgSetupDimTimeout", tr("Minutes until the display dims"), 1, kMaxDimMinutes);
    m_dimTimeout->setSuffix(tr(" min"));
    m_dimLevel = spin("tgSetupDimLevel", tr("Brightness of the dimmed display"), 0, kMaxDimLevel);
    generalForm->addRow(tr("Dim display after:"), m_dimTimeout);
    generalForm->addRow(tr("Dimmed brightness:"), m_dimLevel);
    for (QWidget* field : std::initializer_list<QWidget*>{m_name, m_backlight, m_dimTimeout, m_dimLevel}) {
        m_tunerParts << field << generalForm->labelForField(field);
    }
    // AetherSDR's own setting, so it takes effect at once, without Apply.
    auto* scale = new QWidget;
    auto* scaleLayout = new QVBoxLayout(scale);
    scaleLayout->setContentsMargins(0, 0, 0, 0);
    auto* autoScale = new QRadioButton(tr("Auto (200 / 2,000 W)"));
    autoScale->setObjectName(QStringLiteral("tgSetupPowerAuto"));
    auto* fixedScale = new QRadioButton(tr("Fixed 600 W"));
    fixedScale->setObjectName(QStringLiteral("tgSetupPower600"));
    for (QRadioButton* button : {autoScale, fixedScale}) {
        button->setAccessibleName(tr("Applet power scale: %1").arg(button->text()));
        button->setToolTip(tr("The scale of the TGXL applet's power meter. It changes at once, without Apply."));
        button->setAccessibleDescription(button->toolTip());
        scaleLayout->addWidget(button);
    }
    const auto showScale = [autoScale, fixedScale](bool fixed) {
        const QSignalBlocker blocker(fixedScale);
        (fixed ? fixedScale : autoScale)->setChecked(true);
    };
    showScale(TunerPowerRange::isFixed());
    TunerPowerRange::observe(fixedScale, showScale);
    connect(fixedScale, &QRadioButton::toggled, this, [showScale](bool fixed) {
        if (!TunerPowerRange::setFixed(fixed)) {
            showScale(!fixed); // it could not be saved
        }
    });
    generalForm->addRow(tr("Applet power scale:"), scale);
    // Also AetherSDR's own, and at once. TUNE ignores it while a radio relays the tuner.
    auto* carrier = new QCheckBox(tr("Supply radio tune carrier"));
    carrier->setObjectName(QStringLiteral("tgSetupSupplyTuneCarrier"));
    carrier->setAccessibleName(carrier->text());
    carrier->setToolTip(tr("TUNE starts the radio's tune carrier before the tuner's autotune. For a radio "
                           "that is not a FlexRadio; not used while a FlexRadio relays the tuner. "
                           "It changes at once, without Apply."));
    carrier->setAccessibleDescription(carrier->toolTip());
    const auto showCarrier = [carrier](bool on) {
        const QSignalBlocker blocker(carrier);
        carrier->setChecked(on);
    };
    showCarrier(TunerTuneCarrier::isSupplied());
    TunerTuneCarrier::observe(carrier, showCarrier);
    connect(carrier, &QCheckBox::toggled, this, [showCarrier](bool on) {
        if (!TunerTuneCarrier::setSupplied(on)) {
            showCarrier(!on); // it could not be saved
        }
    });
    generalForm->addRow(carrier);
    left->addWidget(general);

    auto* ports = new QGroupBox(tr("Ports"));
    auto* portsLayout = new QVBoxLayout(ports);
    for (size_t index = 0; index < m_ports.size(); ++index) {
        PortWidgets& port = m_ports[index];
        const QString name = portName(index);
        port.rxBypass = check(QStringLiteral("tgSetupPort%1RxBypass").arg(index + 1),
                              tr("%1: bypass the tuner while receiving").arg(name));
        port.tunePtt = check(QStringLiteral("tgSetupPort%1TunePtt").arg(index + 1),
                             tr("%1: key PTT OUT while tuning").arg(name));
        portsLayout->addWidget(port.rxBypass);
        portsLayout->addWidget(port.tunePtt);
    }
    left->addWidget(ports);
    left->addStretch();
    columns->addLayout(left, 1);

    auto* network = new QGroupBox(tr("Network"));
    m_tunerParts << ports << network;
    auto* networkForm = new QFormLayout(network);
    m_dhcp = check(QStringLiteral("tgSetupDhcp"), tr("Get the address automatically (DHCP)"));
    m_address = edit("tgSetupAddress", tr("IP address"));
    m_netmask = edit("tgSetupNetmask", tr("Network mask"));
    m_gateway = edit("tgSetupGateway", tr("Gateway"));
    m_code = edit("tgSetupAuthCode", tr("Remote access code"));
    m_code->setEchoMode(QLineEdit::Password);
    networkForm->addRow(m_dhcp);
    networkForm->addRow(tr("IP address:"), m_address);
    networkForm->addRow(tr("Network mask:"), m_netmask);
    networkForm->addRow(tr("Gateway:"), m_gateway);
    networkForm->addRow(tr("Remote access code:"), m_code);
    auto* right = new QVBoxLayout;
    right->addWidget(network);
    right->addStretch();
    columns->addLayout(right, 1);
    layout->addLayout(columns);

    auto* elsewhere = new QLabel(tr("Firmware upgrades are in 4O3A's Windows utility."));
    elsewhere->setWordWrap(true);
    layout->addWidget(elsewhere);
    layout->addStretch();
    return page;
}

// ── Device state into the widgets ───────────────────────────────────────────

void TunerGeniusSetupDialog::fillDevices(QComboBox* box, const QString& object, const QString& stored) const
{
    box->clear();
    box->addItem(tr("None"), QString());
    for (const Fields& device : m_found.value(object)) {
        const QString serial = device.value(QStringLiteral("serial"));
        if (serial.isEmpty()) {
            continue;
        }
        const QString name = device.value(QStringLiteral("nickname"), device.value(QStringLiteral("name")));
        box->addItem(name.isEmpty() ? serial : QStringLiteral("%1 (%2)").arg(shownName(name), serial), serial);
    }
    selectData(box, stored);
}

void TunerGeniusSetupDialog::populateBands()
{
    struct Row {
        QString key;
        int port;
        int band;
        int antenna;
    };
    QList<Row> rows;
    for (auto it = m_device.cbegin(); it != m_device.cend(); ++it) {
        const QStringList parts = it.key().split(QLatin1Char(' '));
        if (parts.first() == QLatin1String("band") && parts.size() >= 3) {
            rows.append({it.key(), parts.at(1).toInt(), parts.at(2).toInt(), parts.value(3).toInt()});
        }
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return std::tie(a.band, a.port, a.antenna) < std::tie(b.band, b.port, b.antenna);
    });
    const bool antennas = std::any_of(rows.cbegin(), rows.cend(), [](const Row& row) { return row.antenna > 0; });
    m_bands->setHorizontalHeaderLabels({tr("Band"), antennas ? tr("Antenna") : tr("Port"), tr("Minimal SWR"),
                                        tr("Bypass"), tr("From (kHz)"), tr("To (kHz)")});
    m_bandHint->setText(rows.isEmpty()
        ? tr("The tuner reported no bands. It lists them once settings have been saved to it.")
        : tr("The tuner accepts a match at the minimal SWR; a lower one can take longer to find. It does not "
             "tune in a bypassed range."));
    m_bands->setRowCount(static_cast<int>(rows.size()));
    for (int row = 0; row < rows.size(); ++row) {
        const Row& entry = rows.at(row);
        const Fields fields = m_device.value(entry.key);
        const QString place = recordName(entry.key);
        const auto put = [this, row, &place](int column, const QString& text, bool editable) {
            auto* item = new QTableWidgetItem(text);
            if (!editable) {
                item->setFlags(item->flags() & ~Qt::ItemIsEditable);
            } else {
                item->setData(Qt::AccessibleDescriptionRole, QStringLiteral("%1, %2").arg(
                    place, m_bands->horizontalHeaderItem(column)->text()));
            }
            m_bands->setItem(row, column, item);
            return item;
        };
        put(BandName, bandName(entry.band), false)->setData(Qt::UserRole, entry.key);
        put(BandPlace, entry.antenna > 0 ? shownName(fields.value(QStringLiteral("name")))
                                         : portName(entry.port - 1), false);
        put(BandSwr, fields.value(QStringLiteral("min_swr")), true);
        QTableWidgetItem* bypass = put(BandBypass, QString(), false);
        bypass->setFlags(bypass->flags() | Qt::ItemIsUserCheckable);
        bypass->setCheckState(isSet(fields, "bypass") ? Qt::Checked : Qt::Unchecked);
        bypass->setData(Qt::AccessibleTextRole, tr("%1, bypass").arg(place));
        put(BandStart, shownFrequency(fields.value(QStringLiteral("bypass_start"))), true);
        put(BandStop, shownFrequency(fields.value(QStringLiteral("bypass_stop"))), true);
    }
}

void TunerGeniusSetupDialog::populate()
{
    m_populating = true;
    const Fields info = m_device.value(QStringLiteral("info"));
    const bool oneByThree = isSet(info, "3way");
    m_info->setText(tr("Firmware %1 · Serial %2 · %3").arg(
        info.value(QStringLiteral("version")), info.value(QStringLiteral("serial")),
        oneByThree ? tr("1x3 model") : tr("SO2R model")));

    const Fields setup = m_device.value(QStringLiteral("setup"));
    for (size_t index = 0; index < m_ports.size(); ++index) {
        PortWidgets& port = m_ports[index];
        const Fields flex = m_device.value(portKey("flexradio", index));
        port.flexActive->setChecked(isSet(flex, "active"));
        fillDevices(port.radio, QStringLiteral("flexradio"), flex.value(QStringLiteral("serial")));
        port.antenna->clear();
        for (const char* connector : {"ANT1", "ANT2", "XVRT"}) {
            port.antenna->addItem(QLatin1String(connector), QLatin1String(connector));
        }
        selectData(port.antenna, flex.value(QStringLiteral("antenna")));
        port.ptt->clear();
        for (const char* source : {"LAN", "RCA"}) {
            port.ptt->addItem(QLatin1String(source), QLatin1String(source));
        }
        selectData(port.ptt, flex.value(QStringLiteral("source")));

        const Fields cat = m_device.value(portKey("catradio", index));
        port.catActive->setChecked(isSet(cat, "active"));
        port.type->clear();
        port.type->addItem(tr("None"), QStringLiteral("None"));
        for (const char* type : {"ICOM", "KENWOOD", "FT1000", "FTDX"}) {
            port.type->addItem(QLatin1String(type), QLatin1String(type));
        }
        selectData(port.type, cat.value(QStringLiteral("type")));
        port.baud->clear();
        for (const char* baud : {"1200", "2400", "4800", "9600", "19200", "38400", "57600", "115200"}) {
            port.baud->addItem(QLatin1String(baud), QLatin1String(baud));
        }
        selectData(port.baud, cat.value(QStringLiteral("baud")));
        port.control->clear();
        for (const char* control : {"8N1", "8N2", "9N1", "9N2", "8E1", "8E2", "8O1", "8O2"}) {
            port.control->addItem(QLatin1String(control), QLatin1String(control));
        }
        selectData(port.control, cat.value(QStringLiteral("control")));
        port.civ->setText(cat.value(QStringLiteral("civ")));

        const Fields lan = m_device.value(portKey("lan", index));
        port.lanActive->setChecked(isSet(lan, "active"));
        fillDevices(port.lanDevice, QStringLiteral("lan"), lan.value(QStringLiteral("serial")));

        const QString number = QString::number(index + 1);
        port.rxBypass->setChecked(setup.value(QStringLiteral("bypass") + number) == QLatin1String("1"));
        port.tunePtt->setChecked(setup.value(QStringLiteral("tuneptt") + number) == QLatin1String("1"));
        const bool present = index == 0 || !oneByThree;
        for (QWidget* widget : std::initializer_list<QWidget*>{port.flexGroup, port.catGroup, port.lanGroup,
                                                              port.rxBypass, port.tunePtt}) {
            widget->setVisible(present);
        }
    }

    const QString name = shownName(setup.value(QStringLiteral("nickname")));
    m_name->setMaxLength(std::max(kNameLength, static_cast<int>(name.size()))); // a longer one is not cut
    m_name->setText(name);
    m_backlight->setValue(setup.value(QStringLiteral("backlight")).toInt());
    m_dimTimeout->setValue(dimMinutes(setup));
    m_dimLevel->setValue(setup.value(QStringLiteral("dimlevel")).toInt());
    const Fields ag = m_device.value(QStringLiteral("ag"));
    m_agActive->setChecked(isSet(ag, "active"));
    fillDevices(m_agDevice, QStringLiteral("ag"), ag.value(QStringLiteral("serial")));
    const Fields pgxl = m_device.value(QStringLiteral("pgxl"));
    m_pgxlActive->setChecked(isSet(pgxl, "active"));
    fillDevices(m_pgxlDevice, QStringLiteral("pgxl"), pgxl.value(QStringLiteral("serial")));
    populateBands();
    m_code->setText(setup.value(QStringLiteral("code")));
    const Fields network = m_device.value(QStringLiteral("ifconf"));
    m_dhcp->setChecked(isSet(network, "dhcp"));
    m_address->setText(network.value(QStringLiteral("ip")));
    m_netmask->setText(network.value(QStringLiteral("netmask")));
    m_gateway->setText(network.value(QStringLiteral("gateway")));
    m_populating = false;
}

// ── Widgets into commands ───────────────────────────────────────────────────

TunerGeniusSetupDialog::Records TunerGeniusSetupDialog::wantedRecords(QString* error) const
{
    Records wanted;
    const auto fail = [error](const QString& text) {
        if (error && error->isEmpty()) {
            *error = text;
        }
    };
    if (const Fields stored = m_device.value(QStringLiteral("setup")); !stored.isEmpty()) {
        Fields fields;
        // Only what the tuner reported is sent back; a field whose meaning is
        // not known, such as `tunemethod`, is left alone.
        const auto put = [&fields, &stored](const QString& field, const QString& value) {
            if (stored.contains(field)) {
                fields.insert(field, value);
            }
        };
        const QString storedName = stored.value(QStringLiteral("nickname"));
        // An unedited name keeps its stored spelling.
        const QString name = m_name->text() == shownName(storedName)
            ? storedName : GeniusSetup::deviceName(m_name->text());
        if (name.isEmpty() && !storedName.isEmpty()) {
            fail(tr("Enter a name for the tuner."));
        }
        put(QStringLiteral("nickname"), name);
        const QString code = m_code->text();
        if (code != stored.value(QStringLiteral("code")) && !code.isEmpty()
            && (!validPeripheralAuthCode(code) || code.contains(QLatin1Char('=')))) {
            fail(tr("The remote access code cannot contain spaces, accents, | or =."));
        }
        put(QStringLiteral("code"), code);
        // A value outside the documented range stays until the box is changed.
        const QString storedLight = stored.value(QStringLiteral("backlight"));
        put(QStringLiteral("backlight"),
            m_backlight->value() == qBound(1, storedLight.toInt(), kMaxBacklight)
                ? storedLight : QString::number(m_backlight->value()));
        const QString storedTimeout = stored.value(QStringLiteral("dimtimeout"));
        put(QStringLiteral("dimtimeout"), m_dimTimeout->value() == dimMinutes(stored)
                ? storedTimeout : QString::number(m_dimTimeout->value() * 60));
        const QString storedLevel = stored.value(QStringLiteral("dimlevel"));
        put(QStringLiteral("dimlevel"), m_dimLevel->value() == qBound(0, storedLevel.toInt(), kMaxDimLevel)
                ? storedLevel : QString::number(m_dimLevel->value()));
        for (size_t index = 0; index < m_ports.size(); ++index) {
            const QString number = QString::number(index + 1);
            put(QStringLiteral("bypass") + number, flag(m_ports[index].rxBypass->isChecked()));
            put(QStringLiteral("tuneptt") + number, flag(m_ports[index].tunePtt->isChecked()));
        }
        wanted.insert(QStringLiteral("setup"), fields);
    }
    // What the tuner already has is not judged, so an odd value in it does not
    // stop the other settings from being changed.
    const auto put = [this, &wanted, &fail](const QString& key, const Fields& fields, const QString& problem) {
        if (!problem.isEmpty() && !setCommand(key, m_device.value(key), fields).isEmpty()) {
            fail(problem);
        }
        wanted.insert(key, fields);
    };
    const auto hasEmpty = [](const Fields& fields) {
        return std::any_of(fields.cbegin(), fields.cend(), [](const QString& value) { return value.isEmpty(); });
    };
    for (size_t index = 0; index < m_ports.size(); ++index) {
        const PortWidgets& port = m_ports[index];
        if (const QString key = portKey("flexradio", index); m_device.contains(key)) {
            QString problem;
            Fields fields{{QStringLiteral("active"), flag(port.flexActive->isChecked())}};
            if (port.flexActive->isChecked()) {
                const QString serial = port.radio->currentData().toString();
                if (serial.isEmpty()) {
                    problem = tr("Choose the FlexRadio on %1.").arg(portName(index));
                }
                fields.insert(QStringLiteral("serial"), serial);
                fields.insert(QStringLiteral("antenna"), port.antenna->currentData().toString());
                fields.insert(QStringLiteral("source"), port.ptt->currentData().toString());
                if (problem.isEmpty() && hasEmpty(fields)) {
                    problem = tr("Choose the antenna and PTT source on %1.").arg(portName(index));
                }
            }
            put(key, fields, problem);
        }
        if (const QString key = portKey("catradio", index); m_device.contains(key)) {
            QString problem;
            Fields fields{{QStringLiteral("active"), flag(port.catActive->isChecked())}};
            if (port.catActive->isChecked()) {
                const QString type = port.type->currentData().toString();
                fields.insert(QStringLiteral("type"), type);
                fields.insert(QStringLiteral("baud"), port.baud->currentData().toString());
                fields.insert(QStringLiteral("control"), port.control->currentData().toString());
                if (type.isEmpty() || type == QLatin1String("None")) {
                    problem = tr("Choose the radio type on %1.").arg(portName(index));
                } else if (hasEmpty(fields)) {
                    problem = tr("Choose the baud rate and format on %1.").arg(portName(index));
                }
                if (type == QLatin1String("ICOM")) {
                    static const QRegularExpression hex(QStringLiteral("^[0-9A-Fa-f]{1,2}$"));
                    if (problem.isEmpty() && !hex.match(port.civ->text()).hasMatch()) {
                        problem = tr("The CI-V address on %1 must be a hexadecimal number from 00 to FF.")
                                      .arg(portName(index));
                    }
                    const QString stored = m_device.value(key).value(QStringLiteral("civ"));
                    fields.insert(QStringLiteral("civ"),
                                  sameCiv(stored, port.civ->text()) ? stored : port.civ->text());
                }
            }
            put(key, fields, problem);
        }
    }
    const auto link = [this, &put](const QString& key, const QCheckBox* active,
                                             const QComboBox* device, const QString& missing) {
        if (!m_device.contains(key)) {
            return;
        }
        // The whole record goes back, `bind` of a Power Genius unchanged.
        QString problem;
        Fields fields = m_device.value(key);
        fields.insert(QStringLiteral("active"), flag(active->isChecked()));
        if (active->isChecked()) {
            const QString serial = device->currentData().toString();
            if (serial.isEmpty()) {
                problem = missing;
            }
            fields.insert(QStringLiteral("serial"), serial);
        }
        put(key, fields, problem);
    };
    link(QStringLiteral("ag"), m_agActive, m_agDevice, tr("Choose the Antenna Genius."));
    link(QStringLiteral("pgxl"), m_pgxlActive, m_pgxlDevice, tr("Choose the Power Genius."));
    for (size_t index = 0; index < m_ports.size(); ++index) {
        link(portKey("lan", index), m_ports[index].lanActive, m_ports[index].lanDevice,
             tr("Choose the LAN device on %1.").arg(portName(index)));
    }
    addWantedBands(wanted, error);
    if (const Fields stored = m_device.value(QStringLiteral("ifconf")); !stored.isEmpty()) {
        QString problem;
        Fields fields = stored;
        fields.insert(QStringLiteral("dhcp"), flag(m_dhcp->isChecked()));
        if (!m_dhcp->isChecked()) {
            for (const auto& [field, line] : {std::pair{QStringLiteral("ip"), m_address},
                                              std::pair{QStringLiteral("netmask"), m_netmask},
                                              std::pair{QStringLiteral("gateway"), m_gateway}}) {
                const QString text = line->text().trimmed();
                const QHostAddress parsed(text);
                // Qt also reads short forms: "192.0.2" would become 192.0.0.2.
                if (problem.isEmpty()
                    && (parsed.protocol() != QAbstractSocket::IPv4Protocol || parsed.toString() != text)) {
                    problem = tr("%1 is not a valid IPv4 address.").arg(line->accessibleName());
                }
                fields.insert(field, text);
            }
        }
        put(QStringLiteral("ifconf"), fields, problem);
    }
    return wanted;
}

void TunerGeniusSetupDialog::addWantedBands(Records& wanted, QString* error) const
{
    const auto fail = [error](const QString& text) {
        if (error && error->isEmpty()) {
            *error = text;
        }
    };
    bool edited = false;
    for (int row = 0; row < m_bands->rowCount(); ++row) {
        const QString key = m_bands->item(row, BandName)->data(Qt::UserRole).toString();
        const Fields stored = m_device.value(key);
        if (stored.isEmpty()) {
            continue;
        }
        Fields fields;
        const bool bypass = m_bands->item(row, BandBypass)->checkState() == Qt::Checked;
        fields.insert(QStringLiteral("bypass"), flag(bypass));
        // An unedited number keeps its stored spelling.
        const auto number = [&](int column, const QString& field, const QString& shown) {
            const QString text = m_bands->item(row, column)->text().trimmed();
            if (text == shown) {
                fields.insert(field, stored.value(field));
                return stored.value(field).toDouble();
            }
            bool ok = text.isEmpty();
            const double value = ok ? 0.0 : text.toDouble(&ok);
            if (!ok || !std::isfinite(value) || value < 0.0 || value > 99999.0) {
                fail(tr("%1: \"%2\" is not a valid number.").arg(recordName(key), text));
                return 0.0;
            }
            fields.insert(field, QString::number(value, 'f', 2));
            return value;
        };
        const QString storedSwr = stored.value(QStringLiteral("min_swr"));
        const double swr = number(BandSwr, QStringLiteral("min_swr"), storedSwr);
        const double from = number(BandStart, QStringLiteral("bypass_start"),
                                   shownFrequency(stored.value(QStringLiteral("bypass_start"))));
        const double to = number(BandStop, QStringLiteral("bypass_stop"),
                                 shownFrequency(stored.value(QStringLiteral("bypass_stop"))));
        if (setCommand(key, stored, fields).isEmpty()) {
            continue;
        }
        edited = true;
        if (fields.value(QStringLiteral("min_swr")) != storedSwr && (swr < 1.0 || swr > kMaxMinimalSwr)) {
            fail(tr("%1: the minimal SWR must be from 1.00 to %2.").arg(
                recordName(key), QString::number(kMaxMinimalSwr, 'f', 2)));
        }
        // Below 1000, the frequency was typed in MHz.
        if (bypass && (from < 1000.0 || to <= from)) {
            fail(tr("%1: enter the bypassed range in kHz, the lower frequency first.").arg(recordName(key)));
        }
        wanted.insert(key, fields);
    }
    // The link decides whether the tuner keeps a row for each port or antenna.
    if (edited && wanted.value(QStringLiteral("ag")) != m_device.value(QStringLiteral("ag"))) {
        fail(tr("Apply the Antenna Genius link before you change the bands."));
    }
}

QList<TunerGeniusSetupDialog::Change> TunerGeniusSetupDialog::pendingChanges(QString* error) const
{
    QList<Change> changes;
    const Records wanted = wantedRecords(error);
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        const QString command = setCommand(it.key(), m_device.value(it.key()), it.value());
        if (!command.isEmpty()) {
            changes.append({it.key(), it.value(), command});
        }
    }
    // The network change goes last, once the others are accepted.
    std::stable_partition(changes.begin(), changes.end(),
                          [](const Change& change) { return change.key != QLatin1String("ifconf"); });
    return changes;
}

void TunerGeniusSetupDialog::updateState()
{
    if (m_populating) {
        return;
    }
    const bool ready = m_loaded && !m_busy;
    // All but the applet power scale and the tune carrier, which are AetherSDR's own.
    for (QWidget* part : std::as_const(m_tunerParts)) {
        part->setEnabled(ready);
    }
    m_reload->setEnabled(!m_busy && m_tuner && m_tuner->isConnected());
    QString error;
    const qsizetype changes = ready ? pendingChanges(&error).size() : 0;
    m_apply->setEnabled(ready && (changes > 0 || m_unsaved) && error.isEmpty());
    m_apply->setAccessibleDescription(m_apply->isEnabled() ? tr("Saves the changes to the tuner.")
        : !error.isEmpty() ? error : tr("There are no changes to apply."));
    m_apply->setToolTip(m_apply->accessibleDescription());
    for (const PortWidgets& port : m_ports) {
        const bool flex = port.flexActive->isChecked();
        for (QComboBox* box : {port.radio, port.antenna, port.ptt}) {
            setAvailable(box, flex, tr("Used only when the port follows a FlexRadio."));
        }
        const bool cat = port.catActive->isChecked();
        for (QComboBox* box : {port.type, port.baud, port.control}) {
            setAvailable(box, cat, tr("Used only when the port reads CAT or CI-V."));
        }
        setAvailable(port.civ, cat && port.type->currentData().toString() == QLatin1String("ICOM"),
                     tr("Used only for an ICOM radio."));
    }
    const QString missing = tr("The tuner did not report this setting.");
    const auto linkState = [this, &missing](const QString& key, QCheckBox* active, QComboBox* device) {
        const bool known = m_device.contains(key);
        setAvailable(active, known, missing);
        setAvailable(device, known && active->isChecked(),
                     known ? tr("Used only when the link is on.") : missing);
    };
    linkState(QStringLiteral("ag"), m_agActive, m_agDevice);
    linkState(QStringLiteral("pgxl"), m_pgxlActive, m_pgxlDevice);
    for (size_t index = 0; index < m_ports.size(); ++index) {
        linkState(portKey("lan", index), m_ports[index].lanActive, m_ports[index].lanDevice);
    }
    const Fields setup = m_device.value(QStringLiteral("setup"));
    if (ready) {
        setAvailable(m_dimTimeout, setup.contains(QStringLiteral("dimtimeout")), missing);
        setAvailable(m_dimLevel, setup.contains(QStringLiteral("dimlevel")), missing);
    }
    for (QLineEdit* line : {m_address, m_netmask, m_gateway}) {
        setAvailable(line, !m_dhcp->isChecked(), tr("Set by DHCP."));
    }
    if (ready && !error.isEmpty()) {
        setStatus(error, true);
        m_editStatus = true;
    } else if (changes > 0) {
        setStatus(tr("Changes not applied. Apply saves them to the tuner."));
        m_editStatus = true;
    } else if (ready && m_editStatus) {
        setStatus(m_unsaved ? unsavedText() : tr("No changes to apply."), m_unsaved);
    }
}

void TunerGeniusSetupDialog::setStatus(const QString& text, bool warning)
{
    m_editStatus = false;
    m_status->setText(text);
    m_status->setAccessibleName(text);
    const QString tone = warning ? QStringLiteral("warning") : QString();
    if (m_status->property("tone").toString() != tone) {
        m_status->setProperty("tone", tone);
        m_status->style()->unpolish(m_status);
        m_status->style()->polish(m_status);
    }
}

QString TunerGeniusSetupDialog::writeBlock() const
{
    const std::optional<bool> keyed = m_tuner ? m_tuner->isKeyed() : std::nullopt;
    if (!keyed) {
        return tr("The tuner has not reported whether it is transmitting or tuning.");
    }
    return *keyed ? tr("The tuner is transmitting or tuning.") : QString();
}

bool TunerGeniusSetupDialog::refuseWhileTransmitting()
{
    const QString block = writeBlock();
    if (block.isEmpty()) {
        return false;
    }
    setStatus(block + QLatin1Char(' ') + tr("Nothing was sent."), true);
    return true;
}

bool TunerGeniusSetupDialog::confirmNetworkChange()
{
    const QPointer<TunerGeniusSetupDialog> self(this);
    QPointer<CanonMessageBox> box = new CanonMessageBox(tr("Change Network Settings"),
        tr("The tuner may restart and come back at another address. If that address is wrong, you may "
           "not be able to reach it without a factory reset at its front panel."), this);
    QPushButton* const cancel = box->addButton(tr("Cancel"), CanonMessageBox::Role::Reject);
    QPushButton* const accept = box->addButton(tr("Apply"), CanonMessageBox::Role::Destructive);
    box->setDefaultButton(cancel);
    const quint64 link = m_link;
    box->exec();
    if (!self || !box) {
        return false;
    }
    const bool accepted = box->clickedButton() == accept;
    box->deleteLater();
    if (!accepted) {
        return false;
    }
    // The answer is for the tuner that was connected when the question opened.
    if (link != m_link) {
        if (!m_busy) {
            setStatus(tr("The connection changed. Nothing was sent."), true);
        }
        return false;
    }
    return !m_busy && m_loaded && m_tuner && m_tuner->isConnected() && !refuseWhileTransmitting();
}

void TunerGeniusSetupDialog::apply()
{
    QString error;
    const QList<Change> changes = pendingChanges(&error);
    if (m_busy || !m_loaded || !m_tuner || (changes.isEmpty() && !m_unsaved) || !error.isEmpty()
        || refuseWhileTransmitting()) {
        return;
    }
    const bool network = !changes.isEmpty() && changes.last().key == QLatin1String("ifconf");
    if (network && !confirmNetworkChange()) {
        return;
    }
    if (!m_unsaved) { // else this save also covers changes sent before
        m_restartNote.clear();
    }
    m_unrestarted.clear();
    m_restartNeeded = false;
    m_expected.clear();
    m_expectedSerial = m_device.value(QStringLiteral("info")).value(QStringLiteral("serial"));
    for (const Change& change : changes) {
        // Everything the tuner reported in the record, so that a field this
        // window does not send is also seen to survive.
        Fields expected = m_device.value(change.key);
        expected.insert(change.wanted);
        if (change.key == QLatin1String("ifconf") && isSet(expected, "dhcp")) {
            expected = {{QStringLiteral("dhcp"), flag(true)}}; // the rest is the next lease
        }
        m_expected.insert(change.key, expected);
    }
    if (changes.isEmpty()) { // only the save is sent again
        m_expected = m_device;
        m_expected.remove(QStringLiteral("ifconf"));
    }
    m_busy = true;
    m_writing = true;
    m_sent = false;
    setStatus(tr("Applying…"));
    updateState();
    writeNext(changes);
}

void TunerGeniusSetupDialog::finishWriting(const QString& problem)
{
    m_expected.clear();
    m_restarting = false;
    m_failed = true;
    m_busy = false;
    m_unsaved = m_unsaved || m_sent;
    reload(m_sent ? problem + QLatin1Char(' ')
                        + tr("Changes already sent may stay in use until the tuner restarts.")
                  : problem);
}

void TunerGeniusSetupDialog::noteReconnect(const Change& change)
{
    QString note;
    if (change.key == QLatin1String("ifconf")) {
        note = tr("If its address changed, connect to the new one on the Peripherals page.");
    } else if (change.key == QLatin1String("setup")
               && change.wanted.value(QStringLiteral("code"))
                   != m_device.value(change.key).value(QStringLiteral("code"))) {
        note = tr("Enter the new access code on the Peripherals page before the next remote connection.");
    }
    if (!note.isEmpty() && !m_restartNote.contains(note)) {
        m_restartNote += QLatin1Char(' ') + note;
    }
}

void TunerGeniusSetupDialog::writeNext(QList<Change> remaining)
{
    if (!m_busy || !m_tuner) {
        return;
    }
    if (const QString block = writeBlock(); !block.isEmpty()) {
        finishWriting(block + QLatin1Char(' ') + tr("The changes were not saved."));
        return;
    }
    if (remaining.isEmpty()) {
        save();
        return;
    }
    const Change change = remaining.takeFirst();
    m_tuner->requestConfig(change.command, false, this,
        [this, change, remaining, link = m_link](int code, const QStringList& lines) {
            if (linkChanged(link)) {
                return;
            }
            if (code == 0) {
                m_sent = true;
                noteReconnect(change);
                // "0": the network settings take effect without a restart.
                if (change.key == QLatin1String("ifconf") && lines.value(0) != QLatin1String("0")) {
                    m_restartNeeded = true;
                }
                writeNext(remaining);
                return;
            }
            const QString problem = code > 0
                ? tr("The tuner refused the change to %1 (%2). Nothing was saved.")
                : tr("The change to %1 is not confirmed (%2). Nothing was saved.");
            finishWriting(problem.arg(change.key, errorText(code)));
        });
}

void TunerGeniusSetupDialog::save()
{
    m_restarting = true; // a restarting tuner can drop the link before it answers
    m_saveLink = m_link;
    m_unsaved = true; // until the tuner says otherwise
    m_tuner->expectRestart();
    m_tuner->requestConfig(QStringLiteral("save"), false, this,
        [this, link = m_link](int code, const QStringList&) {
            if (linkChanged(link)) {
                return;
            }
            m_unsaved = code != 0;
            if (code > 0) {
                m_tuner->cancelRestart();
                finishWriting(tr("The tuner refused to save the changes (%1).").arg(errorText(code)));
                return;
            }
            awaitRestart(code != 0 ? tr("Save sent, but not confirmed. The tuner may be restarting.")
                         : m_restartNeeded ? tr("Settings saved. The tuner is restarting.")
                                           : tr("Settings saved. Reading them back…"),
                         code == 0);
        });
}

void TunerGeniusSetupDialog::awaitRestart(const QString& message, bool confirmed)
{
    m_busy = false;
    m_writing = false;
    m_loaded = false;
    updateState();
    setStatus(message + m_restartNote, !confirmed);
    if (std::exchange(m_closeWhenDone, false) && confirmed) {
        reject();
        return;
    }
    // A dropped link is read again on reconnect. The tuner may also carry on
    // without restarting, or go away without closing the link.
    m_probesLeft = kProbes;
    m_probe.start(m_restartNeeded || !confirmed ? kProbeIntervalMs : kReadBackDelayMs);
}

void TunerGeniusSetupDialog::probeRestart()
{
    m_probe.stop();
    if (!m_restarting || m_busy || !m_tuner || !m_tuner->isConnected()) {
        return;
    }
    if (m_probesLeft-- <= 0) {
        setStatus(tr("The tuner has not answered since the save. Check it, then click Reload."), true);
        return;
    }
    m_tuner->requestConfig(QStringLiteral("info"), false, this,
        [this, link = m_link](int code, const QStringList&) {
            if (link != m_link || !m_restarting || m_busy || !m_tuner || !m_tuner->isConnected()) {
                return;
            }
            if (code == 0) {
                reload();
            } else {
                m_probe.start(kProbeIntervalMs);
            }
        });
}

} // namespace AetherSDR
