#pragma once

#include "core/RadioMessageTypes.h"

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

#include <chrono>

class QMainWindow;

namespace AetherSDR {

class FramelessMessageBox;

class RadioMessagePresenter : public QObject {
    Q_OBJECT
public:
    explicit RadioMessagePresenter(QMainWindow* window,
                                   std::chrono::milliseconds repeatWindow = std::chrono::seconds(5));

    void present(const QString& text, MessageSeverity severity);

private:
    struct Notice {
        QString text;
        MessageSeverity severity;
        bool operator==(const Notice&) const = default;
    };

    void showOnStatusBar(const QString& text);
    void showInDialog(const Notice& notice);

    QMainWindow* m_window;
    std::chrono::milliseconds m_repeatWindow;
    QPointer<FramelessMessageBox> m_box;
    QList<Notice> m_notices;
    bool m_noticesDropped{false};
    QElapsedTimer m_sinceAcknowledged;
    QElapsedTimer m_sinceWarningRepeat;
};

}
