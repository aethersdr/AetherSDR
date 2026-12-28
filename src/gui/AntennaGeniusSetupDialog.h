#pragma once

#include "CanonWindow.h"
#include "models/AntennaGeniusSettingsFile.h"

#include <QHash>
#include <QList>
#include <QMap>
#include <QPair>
#include <QPointer>
#include <QStringList>

#include <array>
#include <functional>
#include <optional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTabWidget;

namespace AetherSDR {

class AntennaGeniusModel;

// The configuration stored in a 4O3A Antenna Genius: antenna names and band
// permissions, band edges, each port's band source and radio, output groups
// and outputs, device, network and stack settings. Non-modal.
//
// The window edits a copy of what the device reported. Apply sends only the
// records that changed, one at a time, stops at the first refusal, then reads
// everything back and names any setting the device did not keep.
// Commands: https://github.com/4o3a/genius-api-docs/wiki
class AntennaGeniusSetupDialog : public CanonWindow {
    Q_OBJECT

public:
    explicit AntennaGeniusSetupDialog(AntennaGeniusModel* model, QWidget* parent = nullptr);

    // Raise the owner's setup window, creating it if none is open.
    static void open(AntennaGeniusModel* model, QWidget* owner);
    // Enable a button that opens the window while an Antenna Genius (not a
    // ShackSwitch, which shares the model) is connected, and say why if not.
    static void updateOpener(QPushButton* button, bool connected);

    using Fields = AntennaGeniusSettingsFile::Fields;
    // Keyed "antenna 3", "band 12", "conf": the words a `set` command takes.
    using Records = AntennaGeniusSettingsFile::Records;

    // "antenna 1 name=A tx=0000" -> {"antenna 1", fields}; values may be empty.
    static QPair<QString, Fields> parseRecord(const QString& line);
    // The `set` command that turns `current` into `wanted`; empty if equal.
    static QString setCommand(const QString& key, const Fields& current, const Fields& wanted);
    // A name as the device stores it: printable characters, '_' for spaces.
    static QString deviceName(const QString& text);

public slots:
    // Closing during Apply waits until it is done; a problem keeps the window open.
    void reject() override;

private:
    struct Change {
        QString key;
        Fields wanted;
        QString command;
    };

    QWidget* buildAntennasTab();
    QWidget* buildBandsTab();
    QWidget* buildPortsTab();
    QWidget* buildOutputsTab();
    QWidget* buildDeviceTab();
    QWidget* buildUnitsCard();
    QWidget* buildAdvancedTab();

    // An Antenna Genius the operator can connect to.
    struct Unit {
        QString name;
        QString serial;    // empty if known only by its address
        QString host;
        quint16 port{0};
        QString state;
        bool live{false};  // connected, or being connected
        QString address() const { return QStringLiteral("%1:%2").arg(host).arg(port); }
    };
    QList<Unit> units() const;
    void showUnits();
    void updateConnectButton();
    void attemptStarted(const QString& host);
    void saveConnectedUnit();
    void connectUnit();

    void reload(const QString& doneMessage = {});
    void readNext(QList<QPair<QString, bool>> remaining, const QString& doneMessage);
    void finishReading(const QString& doneMessage);
    // True if the last read of this record failed.
    bool unread(const QString& key) const;
    QStringList settingsNotKept() const;
    void linkLost();
    // End an operation that restarts the device, without reading it back now.
    void awaitRestart(const QString& message, bool confirmed);
    // True if a reply is for a connection that has since ended.
    bool linkChanged(quint64 link) const;
    void populate();
    // Columns of the permissions table, from the Bands page as it stands.
    void layoutBandColumns();
    void showPermissions();
    void addGroupRow(int id, const Fields& fields);
    void addOutputRow(int id, const Fields& fields);
    void apply();
    void writeNext(QList<Change> remaining);
    void sendNetworkChange(const QString& command);
    // Read everything back, then report `message`.
    void finishWriting(const QString& message, bool failed);
    void runMaintenance(const QString& command, const QString& title, const QString& text,
                        const QString& confirmLabel);
    // The operator's answer; false too if the connection changed meanwhile.
    bool ask(const QString& title, const QString& text, const QString& confirmLabel);
    // ask(), and the device can still be written to.
    bool confirm(const QString& title, const QString& text, const QString& confirmLabel);
    bool refuseWhileTransmitting();

    // The settings file covers these four lists; false if one was not read.
    bool fileListsRead();
    QString chooseFile(bool save);
    void exportSettings();
    void importSettings();
    void showImported(const AntennaGeniusSettingsFile::Contents& contents, const QString& fileName);

    Records wantedRecords(QString* error) const;
    QList<Change> pendingChanges(QString* error) const;
    // What `changes` take out of use on the device; empty if nothing.
    QString removalText(const QList<Change>& changes) const;
    void updateState();
    void setStatus(const QString& text, bool warning = false);
    static QString errorText(int code);

    struct PortWidgets {
        QComboBox* source{nullptr};
        QComboBox* band{nullptr};
        QComboBox* radio{nullptr};
        QComboBox* antenna{nullptr};
        QComboBox* ptt{nullptr};
        QLabel* live{nullptr};
    };

    QPointer<AntennaGeniusModel> m_model;
    Records m_device;             // as last read
    Records m_lastWanted;         // accepted writes, checked against the read-back
    QList<Fields> m_radios;
    QList<Fields> m_stackPeers;
    QList<QPair<int, QString>> m_bandColumns;    // band and name of each band column
    QHash<int, std::array<quint16, 3>> m_masks;   // antenna -> tx, rx, inband
    QStringList m_unread;         // failed reads, as shown to the operator
    QStringList m_unreadCommands;
    QString m_networkCommand;     // sent once the other changes are read back
    quint64 m_link{0};            // changes whenever the device connects or disconnects
    bool m_writing{false};        // Apply is running, including its read-back
    bool m_restarting{false};     // a command that restarts the device was sent
    bool m_closeWhenDone{false};
    bool m_busy{false};
    bool m_failed{false};         // the message reload() ends with is a failure
    bool m_loaded{false};
    bool m_populating{true};      // until the constructor has built every page

    QTabWidget* m_tabs{nullptr};
    QLabel* m_notice{nullptr};
    QLabel* m_status{nullptr};
    QPushButton* m_apply{nullptr};
    QPushButton* m_reload{nullptr};
    QComboBox* m_permission{nullptr};
    QTableWidget* m_antennas{nullptr};
    QTableWidget* m_bands{nullptr};
    std::array<PortWidgets, 2> m_ports;
    QLabel* m_outputsHint{nullptr};
    QTableWidget* m_groups{nullptr};
    QTableWidget* m_outputs{nullptr};
    QList<Unit> m_units;          // as listed
    QTableWidget* m_unitTable{nullptr};
    QPushButton* m_connectUnit{nullptr};
    QString m_connectingTo;       // chosen here, no outcome yet
    bool m_attemptStarted{false};
    std::optional<Unit> m_saveOnConnect;  // its address is saved once it connects
    QWidget* m_deviceSettings{nullptr};
    QLabel* m_info{nullptr};
    QLineEdit* m_name{nullptr};
    QComboBox* m_inbandPort{nullptr};
    QCheckBox* m_bandProtection{nullptr};
    QLabel* m_bandProtectionHint{nullptr};
    QPushButton* m_addGroup{nullptr};
    QPushButton* m_addOutput{nullptr};
    QCheckBox* m_dhcp{nullptr};
    QLineEdit* m_address{nullptr};
    QLineEdit* m_netmask{nullptr};
    QLineEdit* m_gateway{nullptr};
    QLineEdit* m_authCode{nullptr};
    QCheckBox* m_stackInUse{nullptr};
    QComboBox* m_stackSerial{nullptr};
    QComboBox* m_stackMode{nullptr};
};

} // namespace AetherSDR
