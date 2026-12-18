// MainWindow_Mfj998.cpp: the MFJ-998 IntelliTuner, wired to its applet.
//
// The tuner is independent of every amplifier: it gets only the rig's
// transmit state. Its power readings are its own.

#include "MainWindow.h"

#include "AppletPanel.h"
#include "Mfj998Applet.h"
#include "core/Mfj998Settings.h"
#include "models/RadioModel.h"
#include "models/TransmitModel.h"

namespace AetherSDR {

void MainWindow::wireMfj998()
{
    Mfj998Applet* applet = m_appletPanel->mfj998Applet();

    connect(&m_mfj998Conn, &Mfj998Connection::statusChanged, applet, &Mfj998Applet::setSnapshot);
    connect(&m_mfj998Conn, &Mfj998Connection::connected, this, [this]() {
        m_appletPanel->setMfj998Visible(true);
    });
    connect(&m_mfj998Conn, &Mfj998Connection::disconnected, this, [this]() {
        m_appletPanel->setMfj998Visible(false);
    });

    // Reads and writes wait for receive; this is the only input from the rig.
    connect(&m_radioModel.transmitModel(), &TransmitModel::transmittingChanged,
            &m_mfj998Conn, &Mfj998Connection::setTransmitting);
    m_mfj998Conn.setTransmitting(m_radioModel.transmitModel().isTransmitting());

    connect(applet, &Mfj998Applet::tuneRequested, this, [this, applet]() {
        QString why;
        if (!m_mfj998Conn.requestTune(&why)) {
            applet->showRefusal(why);
        }
    });
    connect(applet, &Mfj998Applet::controlRequested, this,
            [this, applet](const QString& action, double value) {
        using C = Mfj998::Control;
        C c = C::CUp;
        int v = 0;
        // L / C keys are one step each (02 / 03 0d 00 01). BYPASS and
        // RESTORE are sequences of their own in the connection.
        QString why;
        if (action == QLatin1String("bypass")) {
            if (!m_mfj998Conn.requestBypass(&why)) {
                applet->showRefusal(why);
            }
            return;
        }
        if (action == QLatin1String("restore")) {
            if (!m_mfj998Conn.requestRestore(&why)) {
                applet->showRefusal(why);
            }
            return;
        }
        if (action == QLatin1String("lUp")) {
            c = C::LUp;
        } else if (action == QLatin1String("lDown")) {
            c = C::LDown;
        } else if (action == QLatin1String("cUp")) {
            c = C::CUp;
        } else if (action == QLatin1String("cDown")) {
            c = C::CDown;
        } else if (action == QLatin1String("cSide")) {
            c = C::CSideToggle;  // 04 00: receive only, checked in the connection
        } else if (action == QLatin1String("antenna")) {
            c = C::Antenna;
            v = int(value);
        } else if (action == QLatin1String("ampRelay")) {
            c = C::AmpRelay;
            v = value != 0 ? 1 : 0;
        } else if (action == QLatin1String("mode")) {
            c = C::TuningMode;
            v = value != 0 ? 1 : 0;
        } else if (action == QLatin1String("store")) {
            c = C::StoreMemory;
        } else {
            applet->showRefusal(QStringLiteral("range"));
            return;
        }
        if (!m_mfj998Conn.requestControl(c, v, &why)) {
            applet->showRefusal(why);
        }
    });

    // BYPASS saved a match: keep it for RESTORE after a restart.
    connect(&m_mfj998Conn, &Mfj998Connection::savedMatchChanged, this, [](int c, int l, int side) {
        Mfj998Settings s = Mfj998Settings::load();
        s.savedCSteps = c;
        s.savedLSteps = l;
        s.savedCSide = side;
        s.save();
    });

    const Mfj998Settings settings = Mfj998Settings::load();
    settings.applyTo(m_mfj998Conn);
    applet->setSnapshot(m_mfj998Conn.snapshot());
    if (!settings.serialPort.isEmpty()
        && PeripheralSettings::autoConnect(QString::fromLatin1(Mfj998Settings::kAutoConnectId))) {
        m_mfj998Conn.open(settings.serialPort);
    }
}

}  // namespace AetherSDR
