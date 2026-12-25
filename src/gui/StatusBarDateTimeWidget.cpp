#include "StatusBarDateTimeWidget.h"

#include "StatusBarCompactLabel.h"
#include "core/AppSettings.h"

#include <QAction>
#include <QActionGroup>
#include <QContextMenuEvent>
#include <QFontMetrics>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionFocusRect>
#include <QTimeZone>
#include <QTimer>
#include <QVBoxLayout>

namespace AetherSDR {
namespace {

const QString kClockKey = QStringLiteral("StatusBarClock");

QDateTime gpsSample(const QString& date, const QString& time)
{
    const QString pattern = QStringLiteral("HH:mm:ss'Z'");
    const QTime parsed = QTime::fromString(time, pattern);
    if (!parsed.isValid() || parsed.toString(pattern) != time) {
        return {};
    }

    // A time-only receiver uses the computer's UTC day. An explicit date
    // must be valid before either part of the sample can be trusted.
    const QDate day = date.isEmpty() ? QDateTime::currentDateTimeUtc().date()
                                     : QDate::fromString(date, Qt::ISODate);
    if (!date.isEmpty() && day.toString(Qt::ISODate) != date) {
        return {};
    }
    return QDateTime(day, parsed, QTimeZone::UTC);
}

} // namespace

StatusBarDateTimeWidget::StatusBarDateTimeWidget(QWidget* parent)
    : QWidget(parent), m_date(new QLabel(this)), m_time(new QLabel(this)),
      m_menu(new QMenu(this))
{
    setObjectName(QStringLiteral("statusBarClock"));
    setFocusPolicy(Qt::StrongFocus);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->setAlignment(Qt::AlignVCenter);
    for (QLabel* label : {m_date, m_time}) {
        applyStatusBarCompactLabelStyle(label, QStringLiteral("{{color.text.secondary}}"));
        label->setAlignment(Qt::AlignCenter);
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        layout->addWidget(label);
    }
    m_date->setAccessibleName(tr("Date"));

    // Reserve the widest clock even in the default mode. The status row
    // determines the minimum width of the entire window.
    m_time->ensurePolished();
    const QFontMetrics metrics = m_time->fontMetrics();
    const int width = qMax(metrics.horizontalAdvance(QStringLiteral("12:59:59 PM UTC")),
                           metrics.horizontalAdvance(QStringLiteral("12:59:59 AM UTC")));
    m_time->setMinimumWidth(qMax(84, width + 16));

    const QJsonObject prefs = QJsonDocument::fromJson(
        AppSettings::instance().value(kClockKey).toByteArray()).object();
    m_menu->setObjectName(QStringLiteral("statusBarClockMenu"));
    const auto addChoice = [this](const QString& title, const QString& first,
                                  const QString& second, bool useSecond) {
        m_menu->addAction(title)->setEnabled(false);
        auto* group = new QActionGroup(m_menu);
        QAction* defaultAction = group->addAction(m_menu->addAction(first));
        QAction* alternate = group->addAction(m_menu->addAction(second));
        defaultAction->setCheckable(true);
        alternate->setCheckable(true);
        (useSecond ? alternate : defaultAction)->setChecked(true);
        return alternate;
    };
    m_local = addChoice(tr("Time zone"), tr("UTC"), tr("Local"),
                        prefs.value("timeZone").toString() == QLatin1String("Local"));
    m_menu->addSeparator();
    m_twelveHour = addChoice(tr("Format"), tr("24-hour"), tr("12-hour (AM/PM)"),
                             prefs.value("format").toString() == QLatin1String("12Hour"));
    m_menu->addSeparator();
    m_showSeconds = m_menu->addAction(tr("Show seconds"));
    m_showSeconds->setCheckable(true);
    m_showSeconds->setChecked(prefs.value("showSeconds").toBool(true));
    connect(m_menu, &QMenu::triggered, this, &StatusBarDateTimeWidget::saveOptions);

    updateDescription();
    refresh();
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &StatusBarDateTimeWidget::refresh);
    timer->start(1000);
}

void StatusBarDateTimeWidget::saveOptions()
{
    const QJsonObject prefs{
        {"timeZone", m_local->isChecked() ? "Local" : "UTC"},
        {"format", m_twelveHour->isChecked() ? "12Hour" : "24Hour"},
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
    const QString name = tr("%1 clock, %2, %3").arg(zone, hourFormat, seconds);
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

void StatusBarDateTimeWidget::setGpsTime(const QString& date, const QString& time)
{
    const QDateTime sample = gpsSample(date, time);
    if (sample != m_gpsUtc) {
        m_gpsUtc = sample;
        m_sampleAge.start();
        refresh();
    }
}

void StatusBarDateTimeWidget::refresh()
{
    const QDateTime utc = m_gpsUtc.isValid() ? m_gpsUtc.addMSecs(m_sampleAge.elapsed())
                                              : QDateTime::currentDateTimeUtc();
    const Options options{m_local->isChecked(), m_twelveHour->isChecked(), m_showSeconds->isChecked()};
    const Display display = format(utc, options, QTimeZone::LocalTime, QLocale::system());
    m_date->setText(display.date);
    m_time->setText(display.time);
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
