#include "models/TransmitInhibitPolicy.h"

#include <iostream>

using namespace AetherSDR;

namespace {

bool expect(bool condition, const char* label)
{
    std::cout << (condition ? "[ OK ] " : "[FAIL] ") << label << '\n';
    return condition;
}

} // namespace

int main()
{
    bool ok = true;

    ok &= expect(!TransmitInhibitPolicy::shouldRestoreInhibitedTxSlice(
                     QStringLiteral("0x40000000"), QStringLiteral("0x40000000"), true, -1, -1),
                 "does not restore an unknown TX slice");
    ok &= expect(!TransmitInhibitPolicy::shouldRestoreInhibitedTxSlice(
                     QStringLiteral("  "), QString(), true, 3, -1),
                 "does not restore a slice without an inhibited panadapter");

    {
        ok &= expect(TransmitInhibitPolicy::shouldRestoreInhibitedTxSlice(
                         QStringLiteral("0x40000000"),
                         QStringLiteral("0x40000000"), true, 3, -1),
                     "restores inhibited TX slice when radio has no current TX slice");
    }

    {
        ok &= expect(TransmitInhibitPolicy::shouldRestoreInhibitedTxSlice(
                         QStringLiteral("0x40000000"),
                         QStringLiteral("0x40000000"), true, 3, 3),
                     "restores inhibited TX slice when it remains current TX");
    }

    {
        ok &= expect(!TransmitInhibitPolicy::shouldRestoreInhibitedTxSlice(
                         QStringLiteral("0x40000000"),
                         QStringLiteral("0x40000000"), true, 3, 4),
                     "does not restore when TX moved to another slice");
    }

    {
        ok &= expect(!TransmitInhibitPolicy::shouldRestoreInhibitedTxSlice(
                         QStringLiteral("0x40000000"),
                         QStringLiteral("0x40000001"), true, 3, -1),
                     "does not restore a slice on another panadapter");
    }

    {
        ok &= expect(!TransmitInhibitPolicy::shouldRestoreInhibitedTxSlice(
                         QStringLiteral("0x40000000"),
                         QStringLiteral("0x40000000"), false, 3, -1),
                     "does not restore a slice we cannot safely claim");
    }

    {
        RadioCapabilities flex;
        flex.hasDaxStreams = true;
        RadioCapabilities hl2;
        hl2.hostModulates = true;
        hl2.takesTxAudioOverSeam = true;
        RadioCapabilities icom;
        icom.takesTxAudioOverSeam = true;
        RadioCapabilities hostModulatedDax = flex;
        hostModulatedDax.hostModulates = true;
        RadioCapabilities seamFedDax = flex;
        seamFedDax.takesTxAudioOverSeam = true;
        ok &= expect(TransmitInhibitPolicy::moxKeysRadioDax(flex),
                     "MOX keys DIGU/DIGL on a radio that modulates its DAX TX stream");
        ok &= expect(!TransmitInhibitPolicy::moxKeysRadioDax(hl2),
                     "a host-modulated radio keeps the DIGU/DIGL voice refusal");
        ok &= expect(!TransmitInhibitPolicy::moxKeysRadioDax(icom),
                     "a seam-fed radio keeps the DIGU/DIGL voice refusal");
        ok &= expect(!TransmitInhibitPolicy::moxKeysRadioDax(hostModulatedDax),
                     "DAX streams on a host-modulated radio keep the refusal");
        ok &= expect(!TransmitInhibitPolicy::moxKeysRadioDax(seamFedDax),
                     "DAX streams on a seam-fed radio keep the refusal");
    }

    return ok ? 0 : 1;
}
