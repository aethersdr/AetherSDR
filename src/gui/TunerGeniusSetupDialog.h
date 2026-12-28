#pragma once

#include "CanonWindow.h"

#include <QList>
#include <QMap>
#include <QPair>
#include <QPointer>
#include <QStringList>
#include <QTimer>

#include <array>

class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;

namespace AetherSDR {

class TgxlConnection;

// The configuration stored in a 4O3A Tuner Genius XL: each port's FlexRadio
// and CAT / CI-V source, name, display, receive bypass, tune PTT and network.
// Non-modal, and needs the direct connection.
//
// The window edits a copy of what the tuner reported. Apply sends only the
// records that changed, one at a time, stops at the first refusal, then sends
// `save`, which restarts the tuner. Once it answers again everything is read
// back, and any setting it did not keep is named.
// Commands: 4O3A "Tuner Genius XL Protocol Description" (linked from #7250).
class TunerGeniusSetupDialog : public CanonWindow {
    Q_OBJECT

public:
    explicit TunerGeniusSetupDialog(TgxlConnection* tuner, QWidget* parent = nullptr);

    // Raise the owner's setup window, creating it if none is open.
    static void open(TgxlConnection* tuner, QWidget* owner);
    // Enable a button that opens the window while the tuner is connected
    // directly, and say why if not.
    static void updateOpener(QPushButton* button, bool connected);

    using Fields = QMap<QString, QString>;
    // Keyed "setup", "ifconf", "flexradio 1", "catradio 2".
    using Records = QMap<QString, Fields>;

    // "catradio ch=1 active=0" -> {"catradio 1", fields}; values may be empty.
    static QPair<QString, Fields> parseRecord(const QString& line);
    // The `set` command that turns `current` into `wanted`; empty if equal.
    static QString setCommand(const QString& key, const Fields& current, const Fields& wanted);

public slots:
    // Closing during Apply waits until it is done; a problem keeps the window open.
    void reject() override;

private:
    struct Change {
        QString key;
        Fields wanted;
        QString command;
    };
    struct PortWidgets {
        QGroupBox* flexGroup{nullptr};
        QCheckBox* flexActive{nullptr};
        QComboBox* radio{nullptr};
        QComboBox* antenna{nullptr};
        QComboBox* ptt{nullptr};
        QGroupBox* catGroup{nullptr};
        QCheckBox* catActive{nullptr};
        QComboBox* type{nullptr};
        QComboBox* baud{nullptr};
        QComboBox* control{nullptr};
        QLineEdit* civ{nullptr};
        QCheckBox* rxBypass{nullptr};
        QCheckBox* tunePtt{nullptr};
    };

    QWidget* buildFlexTab();
    QWidget* buildCatTab();
    QWidget* buildDeviceTab();

    void reload(const QString& doneMessage = {});
    void readNext(QList<QPair<QString, bool>> remaining, const QString& doneMessage);
    void finishReading(const QString& doneMessage);
    QStringList settingsNotKept() const;
    void linkLost();
    // True if a reply is for a connection that has since ended.
    bool linkChanged(quint64 link) const;
    void populate();
    void apply();
    void writeNext(QList<Change> remaining);
    void save();
    // Wait for the tuner to answer again after a save; it may not restart.
    void awaitRestart(const QString& message, bool confirmed);
    void probeRestart();
    void finishWriting(const QString& problem);
    bool confirmNetworkChange();
    bool isKeyed() const;
    bool refuseWhileTransmitting();
    void noteTuning(const QMap<QString, QString>& status);

    Records wantedRecords(QString* error) const;
    QList<Change> pendingChanges(QString* error) const;
    void updateState();
    void setStatus(const QString& text, bool warning = false);
    static QString errorText(int code);

    QPointer<TgxlConnection> m_tuner;
    Records m_device;             // as last read
    Records m_expected;           // after an accepted Apply, checked against the read-back
    Records m_unrestarted;        // read back, but the tuner had not restarted yet
    QString m_expectedSerial;     // the tuner m_expected was sent to
    QList<Fields> m_radios;
    QStringList m_unread;         // failed reads, as shown to the operator
    QString m_restartNote;        // added to the messages about this restart
    QTimer m_probe;
    int m_probesLeft{0};
    quint64 m_saveLink{0};        // the connection `save` was sent on
    quint64 m_link{0};            // changes whenever the tuner connects or disconnects
    bool m_writing{false};        // Apply is running
    bool m_sent{false};           // this Apply has sent a change
    bool m_restarting{false};     // `save` was sent and the read-back is still to come
    bool m_closeWhenDone{false};
    bool m_busy{false};
    bool m_tuning{false};
    bool m_failed{false};         // the message reload() ends with is a failure
    bool m_loaded{false};
    bool m_editStatus{false};     // the status is about edits not applied yet
    bool m_populating{true};      // until the constructor has built every page

    QTabWidget* m_tabs{nullptr};
    QLabel* m_status{nullptr};
    QPushButton* m_apply{nullptr};
    QPushButton* m_reload{nullptr};
    std::array<PortWidgets, 2> m_ports;
    QLabel* m_info{nullptr};
    QLineEdit* m_name{nullptr};
    QSpinBox* m_backlight{nullptr};
    QCheckBox* m_dhcp{nullptr};
    QLineEdit* m_address{nullptr};
    QLineEdit* m_netmask{nullptr};
    QLineEdit* m_gateway{nullptr};
    QLineEdit* m_code{nullptr};
};

} // namespace AetherSDR
