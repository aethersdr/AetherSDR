#pragma once

#include "PeripheralConnectionSource.h"

#include <QList>
#include <QSet>
#include <QString>
#include <QWidget>

#include <array>

class QCheckBox;
class QGridLayout;
class QLabel;
class QMenu;
class QPushButton;

namespace AetherSDR {

class AntennaGeniusModel;
class AgAntennaLabel;
class AgPortButton;

// Antenna Genius applet — controls a 4O3A Antenna Genius switch.
//
// Laid out like 4O3A's own utility:
//  - a tile per port: its band source (click to choose another), then its band
//  - a row per antenna: [A] name [B]; in Split RX/TX each button is halved,
//    RX on the left and TX on the right
//  - a status line, only while there is something to report
//  - Split RX/TX
// The connection light is in the title bar; AppletPanel wires it to the signals.
// Connecting is done in Radio Setup → Peripherals.
class AntennaGeniusApplet : public QWidget {
    Q_OBJECT

public:
    explicit AntennaGeniusApplet(QWidget* parent = nullptr);

    enum class Discovery { Start, Skip };
    void setModel(AntennaGeniusModel* model, Discovery discovery = Discovery::Start);
    bool selectAntennaFromShortcut(int portId, int antennaId);
    bool cycleAntennaFromShortcut(int portId);
    bool toggleAutoFromShortcut(int portId);

    PeripheralConnectionSource::Source connectionSource() const { return m_source; }
    // Offline because the connection failed or was lost, not by choice.
    bool connectionLost() const;

signals:
    void connectionSourceChanged();
    void deviceAnswered();   // one per answered ping

private:
    struct PortUi {
        QWidget*     header{nullptr};
        QPushButton* autoButton{nullptr};
        QPushButton* bandButton{nullptr};
        QString      shownBand;
        QList<QWidget*>      cells;       // per antenna, holding its two buttons
        QList<AgPortButton*> rxButtons;   // RX and TX together unless split
        QList<AgPortButton*> txButtons;   // shown only in Split RX/TX
    };
    PortUi& port(int portId) { return m_ports[portId == 1 ? 0 : 1]; }

    bool hasShortcutPort(int portId) const;
    void buildUI();
    void setConnectionSource(bool connected);
    // A null colour token records the status without showing it.
    void setConnectionStatus(const QString& text, const char* colorToken, bool announce = false);
    void showOffline();
    void showConnected(bool announce);
    void announceStatus(const QString& text);
    void clearRows();
    void rebuildAntennaButtons();
    void updatePortDisplay(int portId, bool announceChanges = false);
    void refreshPortHeader(int portId, bool announceChanges = false);
    void refreshAntennaNames();
    void refreshRowVisibility();
    void applyAntennaSelectionMode();
    void showSourceMenu(int portId);
    void showBandMenu(int portId);
    void closePortMenus();
    QMenu* newPortMenu(QPushButton* button, const QString& objectName);

    AntennaGeniusModel* m_model{nullptr};
    bool m_updatingFromModel{false};
    PeripheralConnectionSource::Source m_source{PeripheralConnectionSource::Source::Offline};
    QSet<QString> m_seenSerials;   // Antenna Geniuses present now
    QString m_initializationWarning;
    quint64 m_selectionRefusalGeneration{0};

    std::array<PortUi, 2> m_ports;
    QGridLayout* m_rows{nullptr};
    QList<AgAntennaLabel*> m_nameLabels;
    QLabel*    m_statusLabel{nullptr};
    QCheckBox* m_splitRxTxCheck{nullptr};
};

} // namespace AetherSDR
