#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QString>
#include <QWidget>

class QAction;
class QLabel;
class QLocale;
class QMenu;
class QTimer;
class QTimeZone;

namespace AetherSDR {

class StatusBarDateTimeWidget final : public QWidget {
    Q_OBJECT

public:
    explicit StatusBarDateTimeWidget(QWidget* parent = nullptr);

    // Lock and fix changes affect eligibility independently of sample arrival.
    void setGpsTime(const QString& date, const QString& time, bool eligible);
    static QDateTime gpsSample(const QString& date, const QString& time,
                               const QDateTime& receivedUtc);

    struct Options {
        bool local = false;
        bool twelveHour = false;
        bool showSeconds = true;
    };
    struct Display {
        QString date;
        QString time;
    };
    static Display format(const QDateTime& utc, const Options& options,
                          const QTimeZone& localZone, const QLocale& locale);

protected:
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void refresh();
    void updateDescription();
    void saveOptions();

    class TimeLabel;
    QLabel* m_date;
    TimeLabel* m_time;
    QTimer* m_timer;
    QMenu* m_menu;
    QAction* m_local;
    QAction* m_twelveHour;
    QAction* m_flashing;
    QAction* m_alternating;
    QAction* m_showSeconds;
    QString m_reportDate;
    QString m_reportTime;
    bool m_gpsEligible{false};
    QDateTime m_gpsUtc;
    QElapsedTimer m_sampleAge;
};

} // namespace AetherSDR
