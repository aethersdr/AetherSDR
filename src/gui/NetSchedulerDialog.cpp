#include "NetSchedulerDialog.h"
#include "CanonIndicators.h"
#include "CanonMessageBox.h"
#include "FramelessResizer.h"
#include "ModemChrome.h"
#include "RoundedMenu.h"
#include "ScopedChildWidget.h"

#include "core/NetRecurrence.h"
#include "core/NetScheduleStore.h"
#include "core/NetScheduleService.h"
#include "core/DigitalVoiceFeature.h"
#include "core/MemoryFieldValues.h"
#include "core/ThemeManager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDateEdit>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QSpinBox>
#include <QStringList>
#include <QTableWidget>
#include <QTimer>
#include <QTimeEdit>
#include <QTimeZone>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {

const char* const kWeekdayCodes[7] = {"MO", "TU", "WE", "TH", "FR", "SA", "SU"};
const char* const kWeekdayShort[7] = {"M", "T", "W", "T", "F", "S", "S"};
const char* const kWeekdayLong[7] = {"Monday",   "Tuesday", "Wednesday", "Thursday",
                                     "Friday",   "Saturday", "Sunday"};

QStringList commonModes()
{
    return filterUnavailableDigitalVoiceModes(
        {"LSB", "USB", "CW", "CWL", "CWU", "AM", "SAM",
         "FM", "NFM", "DFM", "DSTR", "DIGL", "DIGU", "RTTY", "FDVU", "FDVL", "FDV",
         "RAD2"});
}

void selectPresetMode(QComboBox& combo, const QString& mode)
{
    const QString token = MemoryFields::modeToWire(mode);
    if (token.isEmpty()) {
        return;
    }
    // Saved and captured waveforms can extend the common offline choices.
    if (combo.findText(token) < 0) {
        combo.addItem(token);
    }
    combo.setCurrentText(token);
}

// Friendly one-line preview of the next firing, e.g.
// "Next: Tue Jun 23, 8:00 PM CDT" — used in the editor and the table.
QString formatNext(const NetEntry& entry)
{
    const QDateTime occ = NetRecurrence::nextOccurrence(entry, QDateTime::currentDateTimeUtc());
    if (!occ.isValid())
        return QStringLiteral("No upcoming dates");
    const QString when = occ.toString("ddd MMM d, h:mm AP");
    const QString abbr = occ.timeZoneAbbreviation();
    return abbr.isEmpty() ? when : QString("%1 %2").arg(when, abbr);
}

// The canon sheet the AetherRX / AetherTX Settings dialogs wear, plus the
// widgets this window has that they do not: the other spin boxes (as the
// sheet's QSpinBox), the intro and next-firing lines, the hairline between the
// schedule and the tuning preset, and the popups (a combo's list, the date's
// calendar, a field's right-click menu), which would otherwise take the
// sheet's transparent ground.
QString netSchedulerSheet()
{
    return ModemChrome::styleSheet(ModemChrome::Scale::Dialog, ModemChrome::Look::Canon)
        + QStringLiteral(
            "QDoubleSpinBox, QDateTimeEdit { color: {{color.canon.ink}};"
            " background: {{color.canon.control}}; border: 1px solid {{color.canon.lineHi}};"
            " border-radius: 5px; padding: 10px 12px; }"
            "QLabel#netSchedulerIntro, QLabel#netReminderSource { color: {{color.canon.muted}}; }"
            "QLabel#netSchedulerNext { color: {{color.canon.cyan}}; font-weight: 600; }"
            "QFrame#netSchedulerRule { background: {{color.canon.line}}; border: none; }"
            // A weekday chip is one letter in a 34 px button; the canon
            // button's padding would leave it no room.
            "QPushButton#netWeekdayChip { padding: 6px 0px; }"
            "QComboBox QAbstractItemView { color: {{color.canon.inkSoft}};"
            " background: {{color.canon.nested}}; border: 1px solid {{color.canon.lineHi}};"
            " selection-background-color: {{color.canon.cyan}};"
            " selection-color: {{color.canon.onAccent}}; }"
            "QCalendarWidget QWidget { color: {{color.canon.inkSoft}};"
            " background: {{color.canon.nested}}; }"
            "QCalendarWidget QAbstractItemView { selection-background-color: {{color.canon.cyan}};"
            " selection-color: {{color.canon.onAccent}}; }"
            "QMenu { color: {{color.canon.inkSoft}}; background: {{color.canon.raised}};"
            " border: 1px solid {{color.canon.lineHi}}; }"
            "QMenu::item { padding: 4px 18px; }"
            "QMenu::item:selected { color: {{color.canon.keyOnInk|color.canon.onAccent}};"
            " background: {{color.canon.tabOn|color.canon.cyan}}; }"
            "QMenu::item:disabled { color: {{color.control.unavailable}}; }"
            "QMenu::separator { height: 1px; margin: 4px 8px;"
            " background: {{color.canon.line}}; }")
        // On glass, the same table as in the other windows.
        + (glassMenus() ? QStringLiteral(
            "QTableWidget { background: {{color.canon.nested}};"
            " border: 1px solid {{color.canon.line}}; border-radius: 6px; }"
            "QHeaderView { background: transparent; }"
            "QHeaderView::section { color: {{color.canon.cyan}}; background: transparent; }") : QString());
}

// A notice with one OK button, for the window's errors and empty results.
void showNotice(QWidget* parent, const QString& title, const QString& text)
{
    ScopedChildWidget<CanonMessageBox> box(title, text, parent);
    box.get()->setDefaultButton(box.get()->addButton(QStringLiteral("OK"),
                                                     CanonMessageBox::Role::Accept));
    box.get()->exec();
}

QString scheduleError(const QJsonObject& reply)
{
    const QString reason = reply["reason"].toString();
    if (reason == QLatin1String("stale_revision")) {
        return QStringLiteral("This reminder changed. Review its latest version and try again.");
    }
    if (reason == QLatin1String("not_found")) {
        return QStringLiteral("This reminder was removed. Check the schedule and try again.");
    }
    if (reason == QLatin1String("id_conflict")) {
        return QStringLiteral("A reminder with this ID already exists. Review the schedule and try again.");
    }
    if (reason == QLatin1String("invalid_field")) {
        return QStringLiteral("Check the reminder’s %1 and try again.").arg(reply["error"].toString());
    }
    return reply["error"].toString();
}

// --- editor -------------------------------------------------------------
//
// Modal add/edit sheet with the friendly recurrence pattern from the UX
// research: a Repeats preset + interval, conditional weekday chips / monthly
// ordinal, a lead-time preset, and a live "Next: ..." confirmation that updates
// as the user types — so casual operators never see a raw RRULE.

struct EditorControls {
    QLineEdit* name{nullptr};
    QComboBox* freqUnit{nullptr};  // Once/Daily/Weekly/Monthly
    QDateEdit* date{nullptr};      // one-time date (Once)
    QLabel* dateLabel{nullptr};
    QSpinBox* interval{nullptr};
    QLabel* intervalUnit{nullptr};
    QFrame* weekdayRow{nullptr};
    QPushButton* weekdayChips[7]{};
    QFrame* monthlyRow{nullptr};
    QComboBox* monthlyOrdinal{nullptr};
    QComboBox* monthlyWeekday{nullptr};
    QTimeEdit* time{nullptr};
    QComboBox* timezone{nullptr};
    QComboBox* lead{nullptr};
    QDoubleSpinBox* freq{nullptr};
    QComboBox* mode{nullptr};
    QSpinBox* filterLow{nullptr};
    QSpinBox* filterHigh{nullptr};
    QLineEdit* notes{nullptr};
    QLabel* nextLabel{nullptr};
};

QString buildRrule(const EditorControls& c)
{
    const int kind = c.freqUnit->currentIndex();  // 0 once, 1 daily, 2 weekly, 3 monthly
    const int interval = c.interval->value();
    const QString intervalPart = interval > 1 ? QString(";INTERVAL=%1").arg(interval) : QString();

    if (kind == 0)
        return QString();  // one-time / "Repeat = Never"

    if (kind == 1)
        return QString("FREQ=DAILY%1").arg(intervalPart);

    if (kind == 2) {
        QStringList codes;
        for (int i = 0; i < 7; ++i) {
            if (c.weekdayChips[i]->isChecked())
                codes << kWeekdayCodes[i];
        }
        if (codes.isEmpty())
            codes << kWeekdayCodes[0];  // default Monday if no chip is picked
        return QString("FREQ=WEEKLY%1;BYDAY=%2").arg(intervalPart, codes.join(','));
    }

    // Monthly: ordinal combo maps 0..4 -> 1..5, index 5 -> -1 (last).
    const int ordIdx = c.monthlyOrdinal->currentIndex();
    const int ordinal = (ordIdx == 5) ? -1 : ordIdx + 1;
    const int wdIdx = c.monthlyWeekday->currentIndex();  // 0..6 = Mon..Sun
    return QString("FREQ=MONTHLY%1;BYDAY=%2%3")
        .arg(intervalPart)
        .arg(ordinal)
        .arg(kWeekdayCodes[wdIdx]);
}

void loadRuleIntoControls(EditorControls& c, const NetEntry& entry)
{
    NetRecurrence::ParsedRule rule = NetRecurrence::parseRule(entry.rrule);
    c.interval->setValue(rule.interval > 0 ? rule.interval : 1);

    switch (rule.freq) {
    case NetRecurrence::ParsedRule::Freq::Daily:
        c.freqUnit->setCurrentIndex(1);
        break;
    case NetRecurrence::ParsedRule::Freq::Weekly:
        c.freqUnit->setCurrentIndex(2);
        if (rule.weekdays.isEmpty()) {
            const QDate anchor = QDate::fromString(entry.startDate, Qt::ISODate);
            if (anchor.isValid()) {
                rule.weekdays.append(anchor.dayOfWeek());
            }
        }
        for (int i = 0; i < 7; ++i) {
            c.weekdayChips[i]->setChecked(rule.weekdays.contains(i + 1));
        }
        break;
    case NetRecurrence::ParsedRule::Freq::Monthly: {
        c.freqUnit->setCurrentIndex(3);
        const int ordIdx = (rule.monthlyOrdinal == -1) ? 5 : (rule.monthlyOrdinal - 1);
        c.monthlyOrdinal->setCurrentIndex(qBound(0, ordIdx, 5));
        if (rule.monthlyWeekday >= 1 && rule.monthlyWeekday <= 7)
            c.monthlyWeekday->setCurrentIndex(rule.monthlyWeekday - 1);
        break;
    }
    case NetRecurrence::ParsedRule::Freq::Invalid:
        c.freqUnit->setCurrentIndex(2);
        break;
    }
}

// A new net's zone: the system zone when the schedule can save it, else Etc/UTC.
// The system ID can be empty, or a TZ value no zone matches. Another name for
// UTC, such as "UTC", becomes Etc/UTC so the list shows UTC once.
QString defaultNetTimeZone()
{
    const QByteArray system = QTimeZone::systemTimeZoneId();
    if (!QTimeZone::isTimeZoneIdAvailable(system)
        || QTimeZone(system).hasAlternativeName("Etc/UTC")) {
        return QStringLiteral("Etc/UTC");
    }
    return QString::fromUtf8(system);
}

// The default zone, then Etc/UTC, then every other installed zone, each once.
QStringList netTimeZoneChoices()
{
    // Installed zones are read once per run; the system zone can change while
    // the app runs, so the default is read on every call.
    static const QStringList installed = [] {
        const auto ids = QTimeZone::availableTimeZoneIds();
        QStringList names;
        names.reserve(ids.size());
        for (const QByteArray& id : ids) {
            names.append(QString::fromUtf8(id));
        }
        names.removeDuplicates();
        return names;
    }();
    const QString preferred = defaultNetTimeZone();
    const QString utc = QStringLiteral("Etc/UTC");
    QStringList choices = installed;
    choices.removeAll(preferred);
    choices.removeAll(utc);
    choices.prepend(utc);
    if (preferred != utc) {
        choices.prepend(preferred);
    }
    return choices;
}

bool editNetEntry(QWidget* parent, NetEntry& entry,
                  const NetSchedulerDialog::CaptureFn& capture, bool isNew)
{
    const NetSchedulerDialog::CaptureFn captureFn = capture;
    const QPointer<QWidget> parentGuard(parent);
    const QString title = isNew ? QStringLiteral("Add Net") : QStringLiteral("Edit Net");
    ScopedChildWidget<CanonWindow> dialogOwner(title, parent);
    CanonWindow& dlg = *dialogOwner.get();
    dlg.setObjectName(QStringLiteral("netEditorDialog"));
    dlg.setModal(true);
    dlg.setMinimumWidth(560);
    applyCanonSheet(dlg.bodyWidget(), [] {
        // OK is outlined in cyan as the default, as CanonMessageBox draws it.
        return netSchedulerSheet()
            + QStringLiteral("QPushButton:default { color: {{color.canon.cyan}};"
                             " border-color: {{color.canon.cyan}}; }");
    });

    EditorControls c;
    auto* root = new QVBoxLayout(dlg.bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(10);
    root->addWidget(makeCanonHeader(title));

    auto* form = new QFormLayout();
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setSpacing(8);
    root->addLayout(form);

    c.name = new QLineEdit(&dlg);
    c.name->setPlaceholderText(QStringLiteral("e.g. Tuesday County ARES Net"));
    form->addRow(QStringLiteral("Name"), c.name);

    // Repeats row.
    auto* repeatRow = new QHBoxLayout();
    c.freqUnit = new QComboBox(&dlg);
    c.freqUnit->addItems({QStringLiteral("Once (no repeat)"), QStringLiteral("Daily"),
                          QStringLiteral("Weekly"), QStringLiteral("Monthly")});
    c.freqUnit->setCurrentIndex(2);
    repeatRow->addWidget(c.freqUnit);
    auto* everyLabel = new QLabel(QStringLiteral("every"), &dlg);
    repeatRow->addWidget(everyLabel);
    c.interval = new QSpinBox(&dlg);
    c.interval->setRange(1, NetScheduleService::kMaxInterval);
    c.interval->setValue(1);
    repeatRow->addWidget(c.interval);
    c.intervalUnit = new QLabel(QStringLiteral("week(s)"), &dlg);
    repeatRow->addWidget(c.intervalUnit);
    repeatRow->addStretch(1);
    form->addRow(QStringLiteral("Repeats"), repeatRow);

    // One-time date (Once only).
    c.date = new QDateEdit(QDate::currentDate(), &dlg);
    c.date->setCalendarPopup(true);
    c.date->setDisplayFormat(QStringLiteral("ddd MMM d, yyyy"));
    c.dateLabel = new QLabel(QStringLiteral("On date"), &dlg);
    form->addRow(c.dateLabel, c.date);

    // Weekday chips (weekly only).
    c.weekdayRow = new QFrame(&dlg);
    auto* chipRow = new QHBoxLayout(c.weekdayRow);
    chipRow->setContentsMargins(0, 0, 0, 0);
    chipRow->setSpacing(4);
    for (int i = 0; i < 7; ++i) {
        auto* chip = new QPushButton(QString::fromLatin1(kWeekdayShort[i]), c.weekdayRow);
        chip->setObjectName(QStringLiteral("netWeekdayChip"));
        chip->setCheckable(true);
        chip->setFixedWidth(34);
        chip->setCursor(Qt::PointingHandCursor);
        chip->setAccessibleName(QString::fromLatin1(kWeekdayLong[i]));
        c.weekdayChips[i] = chip;
        chipRow->addWidget(chip);
    }
    chipRow->addStretch(1);
    form->addRow(QStringLiteral("On"), c.weekdayRow);

    // Monthly ordinal/weekday (monthly only).
    c.monthlyRow = new QFrame(&dlg);
    auto* monthRow = new QHBoxLayout(c.monthlyRow);
    monthRow->setContentsMargins(0, 0, 0, 0);
    monthRow->setSpacing(6);
    monthRow->addWidget(new QLabel(QStringLiteral("on the"), c.monthlyRow));
    c.monthlyOrdinal = new QComboBox(c.monthlyRow);
    c.monthlyOrdinal->addItems({QStringLiteral("first"), QStringLiteral("second"),
                                QStringLiteral("third"), QStringLiteral("fourth"),
                                QStringLiteral("fifth"), QStringLiteral("last")});
    monthRow->addWidget(c.monthlyOrdinal);
    c.monthlyWeekday = new QComboBox(c.monthlyRow);
    for (int i = 0; i < 7; ++i)
        c.monthlyWeekday->addItem(QString::fromLatin1(kWeekdayLong[i]));
    c.monthlyWeekday->setCurrentIndex(6);  // Sunday default
    monthRow->addWidget(c.monthlyWeekday);
    monthRow->addStretch(1);
    form->addRow(QString(), c.monthlyRow);

    // Time + timezone.
    auto* timeRow = new QHBoxLayout();
    c.time = new QTimeEdit(&dlg);
    c.time->setDisplayFormat(QStringLiteral("h:mm AP"));
    c.time->setTime(QTime(20, 0));
    timeRow->addWidget(c.time);
    c.timezone = new QComboBox(&dlg);
    c.timezone->setObjectName(QStringLiteral("netEditorTimeZone"));
    c.timezone->setEditable(true);
    c.timezone->setInsertPolicy(QComboBox::NoInsert);
    c.timezone->addItems(netTimeZoneChoices());
    timeRow->addWidget(c.timezone, 1);
    form->addRow(QStringLiteral("At"), timeRow);

    // Reminder lead.
    c.lead = new QComboBox(&dlg);
    c.lead->addItem(QStringLiteral("At start time"), 0);
    for (int minutes : {5, 10, 15, 30})
        c.lead->addItem(QStringLiteral("%1 minutes before").arg(minutes), minutes);
    c.lead->addItem(QStringLiteral("1 hour before"), 60);
    c.lead->setCurrentIndex(2);
    form->addRow(QStringLiteral("Remind me"), c.lead);

    // Separator, spanning the one form so both halves share a label column.
    auto* sep = new QFrame(&dlg);
    sep->setObjectName(QStringLiteral("netSchedulerRule"));
    sep->setFixedHeight(1);
    form->addRow(sep);

    // Tuning preset.

    auto* freqRow = new QHBoxLayout();
    c.freq = new QDoubleSpinBox(&dlg);
    c.freq->setDecimals(6);
    c.freq->setRange(0.0, 10000.0);
    c.freq->setSuffix(QStringLiteral(" MHz"));
    c.freq->setValue(146.520000);
    freqRow->addWidget(c.freq, 1);
    c.mode = new QComboBox(&dlg);
    c.mode->addItems(commonModes());
    c.mode->setCurrentText(QStringLiteral("FM"));
    freqRow->addWidget(c.mode);
    auto* captureBtn = new QPushButton(QStringLiteral("Capture current VFO"), &dlg);
    captureBtn->setCursor(Qt::PointingHandCursor);
    freqRow->addWidget(captureBtn);
    form->addRow(QStringLiteral("Frequency"), freqRow);

    auto* filterRow = new QHBoxLayout();
    c.filterLow = new QSpinBox(&dlg);
    c.filterLow->setRange(-NetScheduleService::kFilterLimitHz, NetScheduleService::kFilterLimitHz);
    c.filterLow->setSuffix(QStringLiteral(" Hz"));
    c.filterHigh = new QSpinBox(&dlg);
    c.filterHigh->setRange(-NetScheduleService::kFilterLimitHz, NetScheduleService::kFilterLimitHz);
    c.filterHigh->setSuffix(QStringLiteral(" Hz"));
    filterRow->addWidget(c.filterLow);
    filterRow->addWidget(new QLabel(QStringLiteral("to"), &dlg));
    filterRow->addWidget(c.filterHigh);
    filterRow->addStretch(1);
    form->addRow(QStringLiteral("Filter"), filterRow);

    c.notes = new QLineEdit(&dlg);
    c.notes->setPlaceholderText(QStringLiteral("Net control, NetLogger name, etc."));
    form->addRow(QStringLiteral("Notes"), c.notes);

    // Live next-occurrence preview.
    c.nextLabel = new QLabel(&dlg);
    c.nextLabel->setObjectName(QStringLiteral("netSchedulerNext"));
    root->addWidget(c.nextLabel);

    // Cancel, then OK at the far right, as CanonMessageBox lays out its row.
    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(8);
    buttons->addStretch(1);
    auto* cancelBtn = new QPushButton(QStringLiteral("Cancel"), &dlg);
    auto* okBtn = new QPushButton(QStringLiteral("OK"), &dlg);
    okBtn->setDefault(true);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(okBtn);
    root->addLayout(buttons);
    QObject::connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    QObject::connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    // --- behaviour ---
    auto snapshotEntry = [&c, &entry]() {
        NetEntry e = entry;
        e.name = c.name->text();
        e.rrule = buildRrule(c);
        e.timeOfDay = c.time->time().toString("HH:mm");
        e.timezone = c.timezone->currentText().trimmed();
        if (e.rrule.isEmpty())  // one-time: anchor to the chosen date
            e.startDate = c.date->date().toString("yyyy-MM-dd");
        e.reminderLeadMinutes = c.lead->currentData().toInt();
        e.notes = c.notes->text();
        e.preset.freq = c.freq->value();
        e.preset.mode = c.mode->currentText();
        e.preset.rxFilterLow = c.filterLow->value();
        e.preset.rxFilterHigh = c.filterHigh->value();
        return e;
    };

    auto refresh = [&c, everyLabel, snapshotEntry]() {
        const int kind = c.freqUnit->currentIndex();  // 0 once,1 daily,2 weekly,3 monthly
        const bool once = (kind == 0);
        c.intervalUnit->setText(kind == 1   ? QStringLiteral("day(s)")
                                : kind == 2 ? QStringLiteral("week(s)")
                                            : QStringLiteral("month(s)"));
        everyLabel->setVisible(!once);
        c.interval->setVisible(!once);
        c.intervalUnit->setVisible(!once);
        c.dateLabel->setVisible(once);
        c.date->setVisible(once);
        c.weekdayRow->setVisible(kind == 2);
        c.monthlyRow->setVisible(kind == 3);
        c.nextLabel->setText(QStringLiteral("Next: ") + formatNext(snapshotEntry()));
    };

    QObject::connect(c.freqUnit, &QComboBox::currentIndexChanged, &dlg, [refresh](int) { refresh(); });
    QObject::connect(c.interval, &QSpinBox::valueChanged, &dlg, [refresh](int) { refresh(); });
    QObject::connect(c.monthlyOrdinal, &QComboBox::currentIndexChanged, &dlg, [refresh](int) { refresh(); });
    QObject::connect(c.monthlyWeekday, &QComboBox::currentIndexChanged, &dlg, [refresh](int) { refresh(); });
    QObject::connect(c.time, &QTimeEdit::timeChanged, &dlg, [refresh](const QTime&) { refresh(); });
    QObject::connect(c.date, &QDateEdit::dateChanged, &dlg, [refresh](const QDate&) { refresh(); });
    QObject::connect(c.timezone, &QComboBox::currentTextChanged, &dlg, [refresh](const QString&) { refresh(); });
    QObject::connect(c.lead, &QComboBox::currentIndexChanged, &dlg, [refresh](int) { refresh(); });
    for (int i = 0; i < 7; ++i)
        QObject::connect(c.weekdayChips[i], &QPushButton::toggled, &dlg, [refresh](bool) { refresh(); });

    const QPointer<QDialog> dialogGuard(&dlg);
    QObject::connect(captureBtn, &QPushButton::clicked, &dlg,
                     [&c, capture = captureFn, dialogGuard, refresh]() {
        if (!capture) {
            return;
        }
        const MemoryEntry m = capture();
        if (!dialogGuard) {
            return;
        }
        if (m.freq <= 0.0) {
            showNotice(dialogGuard.data(), QStringLiteral("Capture current VFO"),
                       QStringLiteral("Open a slice on a connected radio first."));
            return;
        }
        c.freq->setValue(m.freq);
        selectPresetMode(*c.mode, m.mode);
        c.filterLow->setValue(m.rxFilterLow);
        c.filterHigh->setValue(m.rxFilterHigh);
        refresh();
    });

    // Seed controls from the entry being edited.
    c.name->setText(entry.name);
    if (entry.rrule.trimmed().isEmpty()) {
        if (isNew) {
            // New nets default to Weekly on today's weekday, not Once.
            c.freqUnit->setCurrentIndex(2);
            const int todayDow = QDate::currentDate().dayOfWeek();
            if (todayDow >= 1 && todayDow <= 7)
                c.weekdayChips[todayDow - 1]->setChecked(true);
        } else {
            c.freqUnit->setCurrentIndex(0);  // saved one-time net
        }
    } else {
        loadRuleIntoControls(c, entry);
    }
    {
        const QDate seedDate = QDate::fromString(entry.startDate, "yyyy-MM-dd");
        c.date->setDate(seedDate.isValid() ? seedDate : QDate::currentDate());
    }
    {
        const QTime t = QTime::fromString(entry.timeOfDay, "HH:mm");
        c.time->setTime(t.isValid() ? t : QTime(20, 0));
    }
    if (!entry.timezone.isEmpty()) {
        const int idx = c.timezone->findText(entry.timezone);
        if (idx >= 0)
            c.timezone->setCurrentIndex(idx);
        else
            c.timezone->setCurrentText(entry.timezone);
    }
    if (c.lead->findData(entry.reminderLeadMinutes) < 0) {
        const QString label = entry.reminderLeadMinutes == 1
            ? QStringLiteral("1 minute before")
            : QStringLiteral("%1 minutes before").arg(entry.reminderLeadMinutes);
        c.lead->addItem(label, entry.reminderLeadMinutes);
    }
    c.lead->setCurrentIndex(c.lead->findData(entry.reminderLeadMinutes));
    c.notes->setText(entry.notes);
    if (entry.preset.freq > 0.0)
        c.freq->setValue(entry.preset.freq);
    selectPresetMode(*c.mode, entry.preset.mode);
    c.filterLow->setValue(entry.preset.rxFilterLow);
    c.filterHigh->setValue(entry.preset.rxFilterHigh);

    // On a brand-new net, prefill the preset from the current VFO if available.
    if (isNew && captureFn) {
        const MemoryEntry m = captureFn();
        if (m.freq > 0.0) {
            c.freq->setValue(m.freq);
            selectPresetMode(*c.mode, m.mode);
            c.filterLow->setValue(m.rxFilterLow);
            c.filterHigh->setValue(m.rxFilterHigh);
        }
    }

    refresh();
    // The Dialog-scale field padding (12 px) plus the 1 px border.
    ModemChrome::insetSpinText(&dlg, 13);

    const int resultCode = dlg.exec();
    if (!parentGuard || !dialogOwner || resultCode != QDialog::Accepted) {
        return false;
    }

    NetEntry result = snapshotEntry();
    // Anchor a recurring rule's INTERVAL phasing to today if unset; a one-time
    // net already carries its chosen date in startDate.
    if (!result.rrule.isEmpty() && result.startDate.isEmpty())
        result.startDate = QDate::currentDate().toString("yyyy-MM-dd");
    if (result.name.trimmed().isEmpty())
        result.name = QStringLiteral("Unnamed Net");
    entry = result;
    return true;
}

} // namespace

NetSchedulerDialog::NetSchedulerDialog(NetScheduleService& service, CaptureFn capture, QWidget* parent)
    : CanonWindow(QStringLiteral("Net Scheduler"), parent, Kind::Workspace)
    , m_service(service)
    , m_capture(std::move(capture))
{
    setObjectName(QStringLiteral("netSchedulerDialog"));
    theme::setContainer(this, QStringLiteral("canon/netScheduler"));
    // A workspace tool on the style guide's CanonWindow, like AetherRX and
    // AetherTX: it keeps its position under the key it used as a
    // PersistentDialog (the saved geometry carries over), and resizes from
    // every edge. Its minimum is set once the layout is built.
    setGeometryKey(QStringLiteral("NetSchedulerDialogGeometry"));
    FramelessResizer::install(this);
    applyCanonSheet(bodyWidget(), netSchedulerSheet);

    auto* root = new QVBoxLayout(bodyWidget());
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(10);
    root->addWidget(makeCanonHeader(QStringLiteral("Net Scheduler")));

    auto* intro = new QLabel(
        QStringLiteral("Schedule recurring nets and get a reminder with one-click tuning."),
        bodyWidget());
    intro->setObjectName(QStringLiteral("netSchedulerIntro"));
    root->addWidget(intro);

    m_table = new QTableWidget(bodyWidget());
    m_table->setColumnCount(6);
    m_table->setHorizontalHeaderLabels(
        {QStringLiteral("On"), QStringLiteral("Name"), QStringLiteral("Repeats"),
         QStringLiteral("Next"), QStringLiteral("Frequency"), QStringLiteral("Mode")});
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    // The canon table is monospace and wider per character than the old
    // native font, so the fixed-width columns size to what they hold and the
    // text columns share the rest.
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    m_table->setAccessibleName(QStringLiteral("Scheduled nets"));
    root->addWidget(m_table, 1);
    m_source = new QLabel(bodyWidget());
    m_source->setTextFormat(Qt::PlainText);
    m_source->setObjectName(QStringLiteral("netReminderSource"));
    m_source->setAccessibleName(QStringLiteral("Net schedule source and selected occurrence"));
    m_source->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    m_source->setWordWrap(true);
    root->addWidget(m_source);
    connect(&m_service, &NetScheduleService::changed, this, [this] {
        const auto* item = m_table->item(selectedRow(), 0);
        const QString selected = item ? item->data(Qt::UserRole).toString() : QString{};
        const QDateTime occurrence = m_selectedOccurrence;
        m_selectedOccurrence = {};
        populateTable();
        selectReminder(selected, occurrence);
        updateButtons();
    });

    auto* btnRow = new QHBoxLayout();
    auto* addBtn = new QPushButton(QStringLiteral("Add…"), bodyWidget());
    m_editBtn = new QPushButton(QStringLiteral("Edit…"), bodyWidget());
    m_removeBtn = new QPushButton(QStringLiteral("Remove"), bodyWidget());
    m_toggleBtn = new QPushButton(QStringLiteral("Disable"), bodyWidget());
    m_tuneBtn = new QPushButton(QStringLiteral("Tune Now"), bodyWidget());
    btnRow->addWidget(addBtn);
    btnRow->addWidget(m_editBtn);
    btnRow->addWidget(m_removeBtn);
    btnRow->addWidget(m_toggleBtn);
    btnRow->addWidget(m_tuneBtn);
    btnRow->addStretch(1);
    auto* importBtn = new QPushButton(QStringLiteral("Import…"), bodyWidget());
    auto* exportBtn = new QPushButton(QStringLiteral("Export…"), bodyWidget());
    btnRow->addWidget(importBtn);
    btnRow->addWidget(exportBtn);
    root->addLayout(btnRow);

    connect(addBtn, &QPushButton::clicked, this, &NetSchedulerDialog::onAdd);
    connect(m_editBtn, &QPushButton::clicked, this, &NetSchedulerDialog::onEdit);
    connect(m_removeBtn, &QPushButton::clicked, this, &NetSchedulerDialog::onRemove);
    connect(m_toggleBtn, &QPushButton::clicked, this, &NetSchedulerDialog::onToggleEnabled);
    connect(m_tuneBtn, &QPushButton::clicked, this, &NetSchedulerDialog::onTuneNow);
    connect(importBtn, &QPushButton::clicked, this, &NetSchedulerDialog::onImport);
    connect(exportBtn, &QPushButton::clicked, this, &NetSchedulerDialog::onExport);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this] {
        m_selectedOccurrence = {};
        updateButtons();
    });
    connect(m_table, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        // Finish Qt's table event before an editor loop can delete the table.
        QTimer::singleShot(0, this, &NetSchedulerDialog::onEdit);
    });

    // A disabled net's row is drawn in the theme's muted ink, resolved when
    // the table is filled, so a theme change refills it.
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this] {
        const int row = selectedRow();
        populateTable();
        if (row >= 0)
            m_table->setCurrentCell(row, 1);
        updateMinimumSize();
    });

    populateTable();
    updateButtons();
    updateMinimumSize();
}

// 760x420 fits the canon header, the seven canon buttons on one row and the
// monospace table on macOS. A font with wider metrics grows the minimum to
// what the layout needs, so no button label is clipped at the minimum.
void NetSchedulerDialog::updateMinimumSize()
{
    setMinimumSize(QSize(760, 420).expandedTo(minimumSizeHint()));
}

int NetSchedulerDialog::selectedRow() const
{
    return m_table->currentRow();
}

void NetSchedulerDialog::populateTable()
{
    const QColor muted = ModemChrome::colour("{{color.canon.muted}}", this);
    m_table->setRowCount(m_service.entries().size());
    for (int row = 0; row < m_service.entries().size(); ++row) {
        const NetEntry& e = m_service.entries().at(row);

        auto* onItem = new QTableWidgetItem(e.enabled ? QStringLiteral("✓") : QString());
        onItem->setData(Qt::AccessibleTextRole, e.enabled ? tr("Yes") : tr("No"));
        onItem->setTextAlignment(Qt::AlignCenter);
        onItem->setData(Qt::UserRole, e.id);
        m_table->setItem(row, 0, onItem);

        m_table->setItem(row, 1, new QTableWidgetItem(e.name));
        m_table->setItem(row, 2, new QTableWidgetItem(NetRecurrence::describeRule(e.rrule)));
        m_table->setItem(row, 3, new QTableWidgetItem(e.enabled ? formatNext(e)
                                                                : QStringLiteral("—")));
        m_table->setItem(row, 4,
                         new QTableWidgetItem(QString::number(e.preset.freq, 'f', 4)
                                              + QStringLiteral(" MHz")));
        m_table->setItem(row, 5, new QTableWidgetItem(e.preset.mode));

        if (!e.enabled) {
            for (int col = 0; col < m_table->columnCount(); ++col) {
                if (auto* it = m_table->item(row, col))
                    it->setForeground(muted);
            }
        }
    }
}

void NetSchedulerDialog::updateButtons()
{
    const int row = selectedRow();
    const bool has = row >= 0 && row < m_service.entries().size();
    QStringList detail;
    if (has && !m_service.entries().at(row).sourceUrl.isEmpty()) {
        detail.append(m_service.entries().at(row).sourceUrl);
    }
    if (has && m_selectedOccurrence.isValid()) {
        detail.append(m_selectedOccurrence.toString(Qt::ISODate));
    }
    m_source->setText(detail.join(QStringLiteral(" · ")));
    m_source->setAccessibleDescription(m_source->text());
    m_source->setVisible(!detail.isEmpty());
    m_editBtn->setEnabled(has);
    m_removeBtn->setEnabled(has);
    m_toggleBtn->setEnabled(has);
    m_tuneBtn->setEnabled(has);
    if (has)
        m_toggleBtn->setText(m_service.entries().at(row).enabled ? QStringLiteral("Disable")
                                                       : QStringLiteral("Enable"));
}

QList<NetEntry> NetSchedulerDialog::entries() const
{
    return m_service.entries();
}

void NetSchedulerDialog::selectReminder(const QString& id, const QDateTime& occurrence)
{
    for (int row = 0; row < m_service.entries().size(); ++row) {
        const NetEntry& entry = m_service.entries().at(row);
        if (entry.id == id) {
            m_table->setCurrentCell(row, 1);
            m_selectedOccurrence = {};
            if (occurrence.isValid() && NetRecurrence::nextOccurrence(entry, occurrence.addSecs(-1)) == occurrence) {
                m_selectedOccurrence = occurrence;
            }
            updateButtons();
            return;
        }
    }
}

bool NetSchedulerDialog::writeEntry(const QString& action, const NetEntry& entry)
{
    const auto reply = m_service.write(action, entry, entry.revision);
    if (!reply.value("ok").toBool()) {
        showNotice(this, QStringLiteral("Net Scheduler"), scheduleError(reply));
        return false;
    }
    return true;
}

void NetSchedulerDialog::onAdd()
{
    NetEntry e;
    e.timezone = defaultNetTimeZone();
    const QPointer<NetSchedulerDialog> self(this);
    const CaptureFn capture = m_capture;
    const bool accepted = editNetEntry(this, e, capture, /*isNew=*/true);
    if (!self || !accepted) {
        return;
    }
    e.id = NetScheduleStore::newId();
    if (self->writeEntry("add", e) && self) { self->selectReminder(e.id); }
}

void NetSchedulerDialog::onEdit()
{
    const int row = selectedRow();
    if (row < 0 || row >= m_service.entries().size())
        return;
    NetEntry e = m_service.entries().at(row);
    const QString entryId = e.id;
    const QDateTime occurrence = m_selectedOccurrence;
    const QPointer<NetSchedulerDialog> self(this);
    const CaptureFn capture = m_capture;
    const bool accepted = editNetEntry(this, e, capture, /*isNew=*/false);
    if (!self || !accepted) {
        return;
    }
    if (self->writeEntry("edit", e) && self) {
        self->selectReminder(entryId, occurrence);
    }
}

void NetSchedulerDialog::onRemove()
{
    const int row = selectedRow();
    if (row < 0 || row >= m_service.entries().size())
        return;
    const NetEntry original = m_service.entries().at(row);
    const QString entryName = original.name;
    const QPointer<NetSchedulerDialog> self(this);
    ScopedChildWidget<CanonMessageBox> boxOwner(
        QStringLiteral("Remove Net"),
        QStringLiteral("Remove \"%1\" from your schedule?").arg(entryName), this);
    CanonMessageBox& box = *boxOwner.get();
    box.setDefaultButton(box.addButton(QStringLiteral("Cancel"), CanonMessageBox::Role::Reject));
    QPushButton* removeBtn = box.addButton(QStringLiteral("Remove"),
                                           CanonMessageBox::Role::Destructive);
    removeBtn->setObjectName(QStringLiteral("netRemoveConfirm"));
    box.exec();
    if (!self || !boxOwner || box.clickedButton() != removeBtn) {
        return;
    }
    self->writeEntry("delete", original);
}

void NetSchedulerDialog::onToggleEnabled()
{
    const int row = selectedRow();
    if (row < 0 || row >= m_service.entries().size())
        return;
    NetEntry e = m_service.entries().at(row);
    e.enabled = !e.enabled;
    writeEntry("edit", e);
}

void NetSchedulerDialog::onTuneNow()
{
    const int row = selectedRow();
    if (row < 0 || row >= m_service.entries().size())
        return;
    Q_EMIT tuneRequested(m_service.entries().at(row));
}

void NetSchedulerDialog::onImport()
{
    const QPointer<NetSchedulerDialog> self(this);
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Import Net Schedule"), QString(),
        QStringLiteral("Net schedule (*.json);;All files (*)"));
    if (!self || path.isEmpty()) {
        return;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        showNotice(self.data(), QStringLiteral("Import"),
                   QStringLiteral("Could not open the file."));
        return;
    }
    const auto result = NetScheduleStore::parse(file.readAll());
    if (!result.ok()) {
        showNotice(self.data(), QStringLiteral("Import"),
                   QStringLiteral("Could not read this file:\n%1")
                       .arg(result.errors.join('\n')));
        return;
    }
    if (result.nets.isEmpty()) {
        showNotice(self.data(), QStringLiteral("Import"),
                   QStringLiteral("No nets were found in this file."));
        return;
    }
    const QList<NetEntry> original = self->entries();
    NetScheduleStore::MergePolicy policy = NetScheduleStore::MergePolicy::Duplicate;
    ScopedChildWidget<CanonMessageBox> boxOwner(
        QStringLiteral("Import Net Schedule"),
        QStringLiteral("Importing %1 net(s). How should entries that already "
                       "exist be handled?")
            .arg(result.nets.size()),
        self.data());
    CanonMessageBox& box = *boxOwner.get();
    box.addButton(QStringLiteral("Cancel"), CanonMessageBox::Role::Reject);
    auto* dupBtn = box.addButton(QStringLiteral("Import as new"), CanonMessageBox::Role::Accept);
    auto* overwriteBtn = box.addButton(QStringLiteral("Overwrite"),
                                       CanonMessageBox::Role::Destructive);
    auto* skipBtn = box.addButton(QStringLiteral("Skip existing"), CanonMessageBox::Role::Accept);
    // Return keeps what is already there.
    box.setDefaultButton(skipBtn);
    box.exec();
    if (!self || !boxOwner) {
        return;
    }
    if (box.clickedButton() == skipBtn)
        policy = NetScheduleStore::MergePolicy::Skip;
    else if (box.clickedButton() == overwriteBtn)
        policy = NetScheduleStore::MergePolicy::Overwrite;
    else if (box.clickedButton() == dupBtn)
        policy = NetScheduleStore::MergePolicy::Duplicate;
    else
        return;

    const auto imported = NetScheduleStore::merge(original, result.nets, policy);
    const auto reply = m_service.importEntries(original, imported);
    if (self && !reply["ok"].toBool()) {
        showNotice(self.data(), QStringLiteral("Import Net Schedule"), scheduleError(reply));
    }
}

void NetSchedulerDialog::onExport()
{
    const QPointer<NetSchedulerDialog> self(this);
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Export Net Schedule"), QStringLiteral("net-schedule.json"),
        QStringLiteral("Net schedule (*.json)"));
    if (!self || path.isEmpty()) {
        return;
    }

    const QByteArray json = NetScheduleStore::serialize(
        self->m_service.entries(), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit()) {
        showNotice(self.data(), QStringLiteral("Export"),
                   QStringLiteral("Could not write the file."));
        return;
    }
}

} // namespace AetherSDR
