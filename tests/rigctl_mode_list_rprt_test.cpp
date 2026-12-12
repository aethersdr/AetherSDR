// rigctl `M ?` / `set_mode ?` (mode-list query) framing. Hamlib 4.7 rigctld
// ends the bare reply with RPRT 0, and clients that read the list until RPRT
// (WaveLogGate's QSY path) stall until their own timeout without it.
//
// Socket-free: the protocol object is driven by command text on a model with
// no radio. The query is answered before any slice lookup. Nothing is keyed.

#include "TestSettingsProfile.h"
#include "core/RigctlProtocol.h"
#include "models/RadioModel.h"

#include <QCoreApplication>
#include <QString>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void check(bool ok, const char* what, const QString& got)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) {
        std::printf("       got: %s\n", qPrintable(QString(got).replace('\n', QStringLiteral("\\n"))));
        ++g_failed;
    }
}

const QString kModeList = QStringLiteral("USB LSB CW CWR AM AMS FM PKTUSB PKTLSB RTTY");

void testBareModeListEndsWithRprt()
{
    RadioModel radio;
    RigctlProtocol rig(&radio);

    const QString expected = kModeList + QStringLiteral("\nRPRT 0\n");

    QString reply = rig.handleLine(QStringLiteral("M ? 0"));
    check(reply == expected, "bare 'M ? 0': mode list then RPRT 0", reply);

    reply = rig.handleLine(QStringLiteral("M ?"));
    check(reply == expected, "bare 'M ?': mode list then RPRT 0", reply);

    reply = rig.handleLine(QStringLiteral("\\set_mode ? 0"));
    check(reply == expected, "bare '\\set_mode ? 0': mode list then RPRT 0", reply);
}

void testExtendedModeListUnchanged()
{
    RadioModel radio;
    RigctlProtocol rig(&radio);

    const QString reply = rig.handleLine(QStringLiteral("+M ? 0"));
    check(reply == QStringLiteral("set_mode:\nModes: ") + kModeList
                       + QStringLiteral("\nPassbands: 0\nRPRT 0\n"),
          "extended '+M ? 0': labelled list then RPRT 0", reply);
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("rigctl-mode-list-rprt-test"));
    QCoreApplication app(argc, argv);
    testBareModeListEndsWithRprt();
    testExtendedModeListUnchanged();
    std::printf("%s\n", g_failed == 0 ? "ALL PASSED" : "FAILURES");
    return g_failed == 0 ? 0 : 1;
}
