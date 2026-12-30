#include "StatusBarDateTimeWidget.h"

#include "StatusBarCompactLabel.h"
#include "core/AppSettings.h"

#include <QAccessible>
#include <QAccessibleObject>
#include <QAction>
#include <QActionGroup>
#include <QContextMenuEvent>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QPalette>
#include <QPointer>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionFocusRect>
#include <QTimeZone>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidgetAction>

namespace AetherSDR {
namespace {

const QString kClockKey = QStringLiteral("StatusBarClock");

// QMenu exposes actions to assistive technology, even for widget rows.
// Give each non-selectable title a heading role in the menu tree.
class ClockMenuHeading final : public QAccessibleObject {
public:
    ClockMenuHeading(QWidgetAction* action, QLabel* label)
        : QAccessibleObject(action), m_label(label) {}

    QAccessible::Role role() const override { return QAccessible::Heading; }
    QAccessible::State state() const override
    {
        QAccessible::State result;
        result.invisible = !m_label || !m_label->isVisible();
        return result;
    }
    QString text(QAccessible::Text kind) const override
    {
        return m_label && kind == QAccessible::Name ? m_label->text() : QString();
    }
    QRect rect() const override
    {
        return m_label ? QRect(m_label->mapToGlobal(QPoint()), m_label->size()) : QRect();
    }
    QAccessibleInterface* parent() const override
    {
        return m_label ? QAccessible::queryAccessibleInterface(m_label->parentWidget()) : nullptr;
    }
    int childCount() const override { return 0; }
    QAccessibleInterface* child(int) const override { return nullptr; }
    int indexOfChild(const QAccessibleInterface*) const override { return -1; }

private:
    QPointer<QLabel> m_label;
};

} // namespace

// Keep the ordinary colon-delimited time in QLabel for accessibility and
// automation. Separator animation affects only how the label is painted.
class StatusBarDateTimeWidget::TimeLabel final : public QLabel {
public:
    using QLabel::QLabel;

    void display(const QString& time, QChar separator)
    {
        setText(time);
        if (m_separator != separator) {
            m_separator = separator;
            update();
        }
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const QString time = text();
        const qsizetype end = time.lastIndexOf(u':') + 3;
        const QStringList fields = time.left(end).split(u':');
        const QString suffix = time.mid(end);
        const QFontMetricsF metrics(font());
        const qreal pair = metrics.horizontalAdvance(QStringLiteral("00"));
        const qreal gap = metrics.horizontalAdvance(u':');
        // Reserve both hour digits and the wider meridiem even at 9:59 AM.
        const qreal suffixWidth = qMax(metrics.horizontalAdvance(QString(suffix).replace(u'A', u'P')),
                                       metrics.horizontalAdvance(QString(suffix).replace(u'P', u'A')));
        const qreal total = fields.size() * pair + (fields.size() - 1) * gap + suffixWidth;
        qreal x = (width() - total) / 2;
        QPainter painter(this);
        painter.setPen(palette().color(foregroundRole()));
        for (qsizetype i = 0; i < fields.size(); ++i) {
            if (i > 0) {
                if (!m_separator.isNull()) {
                    painter.drawText(QRectF(x, 0, gap, height()), Qt::AlignCenter | Qt::TextDontClip,
                                     QString(m_separator));
                }
                x += gap;
            }
            painter.drawText(QRectF(x, 0, pair, height()),
                             Qt::AlignRight | Qt::AlignVCenter | Qt::TextDontClip, fields.at(i));
            x += pair;
        }
        painter.drawText(QRectF(x, 0, suffixWidth, height()),
                         Qt::AlignLeft | Qt::AlignVCenter | Qt::TextDontClip, suffix);
    }

private:
    QChar m_separator{u':'};
};

QDateTime StatusBarDateTimeWidget::gpsSample(const QString& date, const QString& time,
                                            const QDateTime& receivedUtc)
{
    const QString pattern = QStringLiteral("HH:mm:ss'Z'");
    const QTime parsed = QTime::fromString(time, pattern);
    if (!parsed.isValid() || parsed.toString(pattern) != time) {
        return {};
    }

    // A time-only report can straddle midnight with the computer. Choose
    // the nearest UTC day, but never adjust an explicit receiver date.
    if (date.isEmpty()) {
        constexpr int kHalfDayMs = 12 * 60 * 60 * 1000;
        const int delta = receivedUtc.time().msecsTo(parsed);
        QDate day = receivedUtc.date();
        if (delta > kHalfDayMs) {
            day = day.addDays(-1);
        } else if (delta < -kHalfDayMs) {
            day = day.addDays(1);
        }
        return QDateTime(day, parsed, QTimeZone::UTC);
    }

    const QDate day = QDate::fromString(date, Qt::ISODate);
    if (day.toString(Qt::ISODate) != date) {
        return {};
    }
    return QDateTime(day, parsed, QTimeZone::UTC);
}

StatusBarDateTimeWidget::StatusBarDateTimeWidget(QWidget* parent)
    : QWidget(parent), m_date(new QLabel(this)), m_time(new TimeLabel(this)),
      m_timer(new QTimer(this)), m_menu(new QMenu(this))
{
    setObjectName(QStringLiteral("statusBarClock"));
    setFocusPolicy(Qt::StrongFocus);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->setAlignment(Qt::AlignVCenter);
    for (QLabel* label : {m_date, static_cast<QLabel*>(m_time)}) {
        applyStatusBarCompactLabelStyle(label, QStringLiteral("{{color.text.secondary}}"));
        label->setAlignment(Qt::AlignCenter);
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        layout->addWidget(label);
    }
    m_date->setAccessibleName(tr("Date"));

    // Reserve the widest clock even in the default mode. The status row
    // determines the minimum width of the entire window.
    m_time->ensurePolished();
    QFont digits = m_time->font();
    digits.setFeature(QFont::Tag("tnum"), 1);
    m_time->setFont(digits);
    const QFontMetrics metrics = m_time->fontMetrics();
    const int width = qMax(metrics.horizontalAdvance(QStringLiteral("12:59:59 PM UTC")),
                           metrics.horizontalAdvance(QStringLiteral("12:59:59 AM UTC")));
    m_time->setMinimumWidth(qMax(84, width + 16));

    const QJsonObject prefs = QJsonDocument::fromJson(
        AppSettings::instance().value(kClockKey).toByteArray()).object();
    m_menu->setObjectName(QStringLiteral("statusBarClockMenu"));
    const auto addGroup = [this](const QString& title) {
        // The application stylesheet paints native menu sections as lines.
        // A label keeps the heading visible while a separator skips keyboard selection.
        auto* heading = new QWidgetAction(m_menu);
        auto* label = new QLabel(title, m_menu);
        applyStatusBarMenuHeadingStyle(label);
        QAccessible::registerAccessibleInterface(new ClockMenuHeading(heading, label));
        heading->setText(title);
        heading->setSeparator(true);
        heading->setDefaultWidget(label);
        m_menu->addAction(heading);
        return new QActionGroup(m_menu);
    };
    const auto addOption = [this](QActionGroup* group, const QString& title, bool selected) {
        QAction* option = group->addAction(m_menu->addAction(title));
        option->setCheckable(true);
        option->setChecked(selected);
        return option;
    };
    auto* zone = addGroup(tr("Time zone"));
    const bool local = prefs.value("timeZone").toString() == QLatin1String("Local");
    addOption(zone, tr("UTC"), !local);
    m_local = addOption(zone, tr("Local"), local);

    auto* formatGroup = addGroup(tr("Format"));
    const bool twelveHour = prefs.value("format").toString() == QLatin1String("12Hour");
    addOption(formatGroup, tr("24-hour"), !twelveHour);
    m_twelveHour = addOption(formatGroup, tr("12-hour (AM/PM)"), twelveHour);

    auto* separators = addGroup(tr("Separator"));
    const QString separator = prefs.value("separator").toString();
    const bool flashing = separator == QLatin1String("Flashing");
    const bool alternating = separator == QLatin1String("Alternating");
    addOption(separators, tr("Steady (:)"), !flashing && !alternating);
    m_flashing = addOption(separators, tr("Flashing (:)"), flashing);
    m_alternating = addOption(separators, tr("Alternating (: / ·)"), alternating);

    m_menu->addSeparator();
    m_showSeconds = m_menu->addAction(tr("Show seconds"));
    m_showSeconds->setCheckable(true);
    m_showSeconds->setChecked(prefs.value("showSeconds").toBool(true));
    connect(m_menu, &QMenu::triggered, this, &StatusBarDateTimeWidget::saveOptions);

    m_timer->setSingleShot(true);
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, &StatusBarDateTimeWidget::refresh);
    updateDescription();
    refresh();
}

void StatusBarDateTimeWidget::saveOptions()
{
    const QJsonObject prefs{
        {"timeZone", m_local->isChecked() ? "Local" : "UTC"},
        {"format", m_twelveHour->isChecked() ? "12Hour" : "24Hour"},
        {"separator", m_flashing->isChecked() ? "Flashing"
                        : m_alternating->isChecked() ? "Alternating" : "Steady"},
        {"showSeconds", m_showSeconds->isChecked()}
    };
    auto& settings = AppSettings::instance();
    settings.setValue(kClockKey, QString::fromUtf8(QJsonDocument(prefs).toJson(QJsonDocument::Compact)));
    settings.save();
    updateDescription();
    refresh();
}

void StatusBarDateTimeWidget::updateDescription()
{
    const QString zone = m_local->isChecked() ? tr("Local") : tr("UTC");
    const QString hourFormat = m_twelveHour->isChecked() ? tr("12-hour (AM/PM)") : tr("24-hour");
    const QString seconds = m_showSeconds->isChecked() ? tr("with seconds") : tr("without seconds");
    const QString separator = m_flashing->isChecked() ? tr("flashing colon")
        : m_alternating->isChecked() ? tr("alternating colon and middle dot") : tr("steady colon");
    const QString name = tr("%1 clock, %2, %3, %4").arg(zone, hourFormat, seconds, separator);
    const QString description = tr("%1. Right-click or press Shift+F10 to change the clock display.")
                                    .arg(name);
    setAccessibleName(name);
    setAccessibleDescription(description);
    setToolTip(description);
    m_time->setAccessibleName(tr("%1 time").arg(zone));
}

StatusBarDateTimeWidget::Display StatusBarDateTimeWidget::format(
    const QDateTime& utc, const Options& options, const QTimeZone& localZone, const QLocale& locale)
{
    const QDateTime display = options.local ? utc.toTimeZone(localZone) : utc;
    QString dateFormat = locale.dateFormat(QLocale::ShortFormat);
    if (!dateFormat.contains(QLatin1String("yyyy"))) {
        dateFormat.replace(QLatin1String("yy"), QLatin1String("yyyy"));
    }
    QString pattern = options.twelveHour ? QStringLiteral("h:mm") : QStringLiteral("HH:mm");
    if (options.showSeconds) {
        pattern += QStringLiteral(":ss");
    }
    if (options.twelveHour) {
        pattern += QStringLiteral(" AP");
    }
    QString time = display.time().toString(pattern);
    if (!options.local) {
        time += options.twelveHour ? QStringLiteral(" UTC") : QStringLiteral("Z");
    }
    return {locale.toString(display.date(), dateFormat), time};
}

void StatusBarDateTimeWidget::setGpsTime(const QString& date, const QString& time, bool eligible)
{
    // Oscillator and partial GPS reports can repeat cached fields. Only
    // a changed timestamp can restart the age, even after a loss of lock.
    if (date != m_reportDate || time != m_reportTime) {
        m_reportDate = date;
        m_reportTime = time;
        m_gpsUtc = gpsSample(date, time, QDateTime::currentDateTimeUtc());
        m_sampleAge.start();
    } else if (eligible == m_gpsEligible) {
        return;
    }
    m_gpsEligible = eligible;
    refresh();
}

void StatusBarDateTimeWidget::refresh()
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QDateTime utc = m_gpsEligible && m_gpsUtc.isValid()
        ? m_gpsUtc.addMSecs(m_sampleAge.elapsed()) : now;
    const Options options{m_local->isChecked(), m_twelveHour->isChecked(), m_showSeconds->isChecked()};
    const Display display = format(utc, options, QTimeZone::LocalTime, QLocale::system());
    m_date->setText(display.date);

    // Anchor each state to a whole computer-clock second so a late GPS
    // report or delayed repaint can't restart the animation.
    const bool oddSecond = now.time().second() % 2 != 0;
    const bool animated = m_flashing->isChecked() || m_alternating->isChecked();
    QChar separator = u':';
    if (animated && oddSecond) {
        separator = m_flashing->isChecked() ? QChar() : QChar(u'·');
    }
    m_time->display(display.time, separator);

    // The GPS and computer clocks can cross their second boundaries separately.
    const int nextSecond = 1000 - utc.time().msec();
    const int nextPulse = 1000 - now.time().msec();
    m_timer->start(animated ? qMin(nextSecond, nextPulse) : nextSecond);
}

void StatusBarDateTimeWidget::contextMenuEvent(QContextMenuEvent* event)
{
    const QPoint pos = event->reason() == QContextMenuEvent::Keyboard
        ? mapToGlobal(rect().center()) : event->globalPos();
    m_menu->popup(pos);
    event->accept();
}

void StatusBarDateTimeWidget::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Menu
        || (event->key() == Qt::Key_F10 && event->modifiers() == Qt::ShiftModifier)) {
        m_menu->popup(mapToGlobal(rect().center()));
        return;
    }
    QWidget::keyPressEvent(event);
}

void StatusBarDateTimeWidget::paintEvent(QPaintEvent* event)
{
    QWidget::paintEvent(event);
    if (hasFocus()) {
        QStyleOptionFocusRect option;
        option.initFrom(this);
        QPainter painter(this);
        style()->drawPrimitive(QStyle::PE_FrameFocusRect, &option, &painter, this);
    }
}

} // namespace AetherSDR
