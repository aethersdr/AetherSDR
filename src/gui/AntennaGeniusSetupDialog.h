#pragma once

#include "CanonWindow.h"

#include <QHash>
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

    using Fields = QMap<QString, QString>;
    // Keyed "antenna 3", "band 12", "conf": the words a `set` command takes.
    using Records = QMap<QString, Fields>;

    // "antenna 1 name=A tx=0000" -> {"antenna 1", fields}; values may be empty.
    static QPair<QString, Fields> parseRecord(const QString& line);
    // The `set` command that turns `current` into `wanted`; empty if equal.
    static QString setCommand(const QString& key, const Fields& current, const Fields& wanted);
    // A name as the device stores it: printable ASCII, '_' for spaces.
    static QString deviceName(const QString& text);

private:
    QWidget* buildAntennasTab();
    QWidget* buildBandsTab();
    QWidget* buildPortsTab();
    QWidget* buildOutputsTab();
    QWidget* buildDeviceTab();
    QWidget* buildAdvancedTab();

    void reload(const QString& doneMessage = {});
    void readNext(QList<QPair<QString, bool>> remaining, const QString& doneMessage);
    void populate();
    void showPermissions();
    void addGroupRow(int id, const Fields& fields);
    void addOutputRow(int id, const Fields& fields);
    void apply();
    void writeNext(QStringList remaining, bool verify);
    void runMaintenance(const QString& command, const QString& title, const QString& text,
                        const QString& confirmLabel);
    bool confirm(const QString& title, const QString& text, const QString& confirmLabel);
    bool refuseWhileTransmitting();

    Records wantedRecords(QString* error) const;
    QStringList pendingCommands(QString* error) const;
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
    Records m_lastWanted;         // checked against the read-back after Apply
    QList<Fields> m_radios;
    QList<Fields> m_stackPeers;
    QHash<int, std::array<quint16, 3>> m_masks;   // antenna -> tx, rx, inband
    QStringList m_unread;         // reads the device refused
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
