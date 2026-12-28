#pragma once

#include "CanonWindow.h"

#include <QList>
#include <QMap>
#include <QPointer>
#include <QStringList>

#include <array>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;

namespace AetherSDR {

class PgxlConnection;

// The configuration stored in a 4O3A Power Genius XL: the radio on each port,
// network, front panel, fan profile and MEffA. Non-modal.
//
// The window edits a copy of what the amplifier reported. Applying writes every
// record, then sends `save`, which stores them and restarts the amplifier. A
// refusal stops it before `save`. Until the restart the amplifier can still
// report the old values, so they are compared once it is back. Commands: docs/pgxl-setup-protocol.md.
class PowerGeniusSetupDialog : public CanonWindow {
    Q_OBJECT

public:
    PowerGeniusSetupDialog(PgxlConnection* connection, std::function<QStringList()> radioSerials,
                           std::function<bool()> radioTransmitting, QWidget* parent = nullptr);

    // Raise the owner's setup window, creating it if none is open.
    // `radioSerials` lists the radios in reach; those of FlexRadios are offered.
    // `radioTransmitting` is asked before every write: in STANDBY the amplifier
    // passes the radio's power through without reporting that it transmits.
    static void open(PgxlConnection* connection, std::function<QStringList()> radioSerials,
                     std::function<bool()> radioTransmitting, QWidget* owner);
    // Enable a button that opens the window while the direct connection is up,
    // and say why if not.
    static void updateOpener(QPushButton* button, bool connected);

    using Fields = QMap<QString, QString>;
    // Keyed "setup", "ifconf", "catradio A", "flexradio B".
    using Records = QMap<QString, Fields>;

    // The command that writes this record.
    static QString writeCommand(const QString& key, const Fields& fields);

public slots:
    // Closing during a save waits until it is done; a problem keeps the window open.
    void reject() override;

private:
    struct Read {
        QString command;
        QString key;
    };
    struct Change {
        QString key;
        Fields wanted;
    };
    struct PortWidgets {
        QCheckBox* flexActive{nullptr};
        QComboBox* serial{nullptr};
        QComboBox* antenna{nullptr};
        QComboBox* ptt{nullptr};
        QCheckBox* catActive{nullptr};
        QComboBox* catType{nullptr};
        QComboBox* baud{nullptr};
        QComboBox* parity{nullptr};
        QComboBox* stopBits{nullptr};
        QLineEdit* civ{nullptr};
    };

    QWidget* buildRadioTab();
    QWidget* buildCatTab();
    QWidget* buildNetworkTab();
    QWidget* buildOtherTab();

    void reload();
    void readNext(QList<Read> remaining);
    void finishReading();
    QStringList settingsNotKept();
    void populate();
    void followStatus(const Fields& status);
    // Add radios found since the lists were filled, keeping what is entered.
    void offerRadios();

    void save();
    void writeNext(QList<Change> remaining);
    void storeConfiguration();
    // Give up on saving, read everything back, then report `problem`.
    void abandonSave(const QString& problem);
    void linkLost();
    bool linkChanged(quint64 link) const;
    bool transmitting() const;
    bool confirmSave(bool networkChange, bool anyChange);

    Records wantedRecords(QString* error) const;
    QList<Change> pendingChanges(QString* error) const;
    bool setupIsComplete() const; // every value `setup` must carry is known
    void updateState();
    void setStatus(const QString& text, bool warning = false);
    static QString errorText(qint64 code);

    QPointer<PgxlConnection> m_connection;
    std::function<QStringList()> m_radioSerials;
    std::function<bool()> m_radioTransmitting;
    Records m_device;            // as last read
    Records m_expected;          // accepted writes, checked against the next read
    QString m_expectedDevice;    // serial number of the amplifier they were sent to
    QString m_problem;           // reported once the settings are read again
    QStringList m_unread;
    QList<Change> m_networkChange;   // sent after the others
    quint64 m_link{0};           // changes whenever the amplifier connects or disconnects
    bool m_busy{false};
    bool m_saving{false};
    bool m_restarting{false};    // `save` was sent, its result not checked yet
    bool m_saveConfirmed{false}; // the amplifier answered `save`
    bool m_reconnected{false};   // the link came back after `save`
    bool m_loaded{false};
    bool m_closeWhenDone{false};
    bool m_populating{true};     // until the constructor has built every page

    QTabWidget* m_tabs{nullptr};
    QLabel* m_status{nullptr};
    QPushButton* m_save{nullptr};
    QPushButton* m_reload{nullptr};
    std::array<PortWidgets, 2> m_ports;
    QLabel* m_info{nullptr};
    QLineEdit* m_name{nullptr};
    QCheckBox* m_dhcp{nullptr};
    QLineEdit* m_address{nullptr};
    QLineEdit* m_netmask{nullptr};
    QLineEdit* m_gateway{nullptr};
    QLineEdit* m_authCode{nullptr};
    QSpinBox* m_led{nullptr};
    QComboBox* m_fan{nullptr};
    QCheckBox* m_meffa{nullptr};
};

} // namespace AetherSDR
