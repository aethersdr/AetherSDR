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

    // The serial engine runs on the ExtControllers thread with the other
    // serial controllers (#502): the wake-to-frame window (30-80 ms) must
    // not wait for painting on the main thread. wireExternalControllers()
    // has started that thread.
    m_mfj998Conn.moveEngineTo(m_extCtrlThread);

    connect(&m_mfj998Conn, &Mfj998Link::statusChanged, applet, &Mfj998Applet::setSnapshot);
    connect(&m_mfj998Conn, &Mfj998Link::connected, this, [this]() {
        m_appletPanel->setMfj998Visible(true);
    });
    connect(&m_mfj998Conn, &Mfj998Link::disconnected, this, [this]() {
        m_appletPanel->setMfj998Visible(false);
    });

    // Reads and writes wait for receive. The rig's TX state and its own TUNE
    // carrier (on-air L / C steps, RFC #8030 condition 1) are the only inputs
    // from the rig. TUNE counts only once the radio reports it: pressed during
    // an SSB over, the local state is on before the carrier is.
    connect(&m_radioModel.transmitModel(), &TransmitModel::transmittingChanged,
            &m_mfj998Conn, &Mfj998Link::setTransmitting);
    m_mfj998Conn.setTransmitting(m_radioModel.transmitModel().isTransmitting());
    connect(&m_radioModel.transmitModel(), &TransmitModel::tuneConfirmedChanged,
            &m_mfj998Conn, &Mfj998Link::setRadioTune);
    m_mfj998Conn.setRadioTune(m_radioModel.transmitModel().isTuneConfirmed());

    // Requests go to the tuner's thread; a refusal comes back as a signal.
    connect(&m_mfj998Conn, &Mfj998Link::refused, applet, &Mfj998Applet::showRefusal);
    connect(applet, &Mfj998Applet::tuneRequested, this, [this]() { m_mfj998Conn.requestTune(); });
    connect(applet, &Mfj998Applet::controlRequested, this,
            [this, applet](const QString& action, double value) {
        using C = Mfj998::Control;
        C c = C::CUp;
        int v = 0;
        // L / C keys are one step each (02 / 03 0d 00 01). BYPASS and
        // RESTORE are sequences of their own in the connection (one 05 01
        // toggle each, verified by reads).
        if (action == QLatin1String("bypass")) {
            m_mfj998Conn.requestBypass();
            return;
        }
        if (action == QLatin1String("restore")) {
            m_mfj998Conn.requestRestore();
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
        } else if (action == QLatin1String("sticky")) {
            c = C::StickyTune;
            v = value != 0 ? 1 : 0;
        } else if (action == QLatin1String("store")) {
            c = C::StoreMemory;
        } else {
            applet->showRefusal(QStringLiteral("range"));
            return;
        }
        m_mfj998Conn.requestControl(c, v);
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
