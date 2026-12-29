#include "gui/TxAudioPathPolicy.h"

#include <cstdio>

using namespace AetherSDR;

int main()
{
    int failures = 0;
    const auto check = [&failures](const char* name, TxAudioPathBlock actual,
                                  TxAudioPathBlock expected) {
        const bool passed = actual == expected;
        std::printf("%s %s\n", passed ? "PASS" : "FAIL", name);
        if (!passed) {
            ++failures;
        }
    };

    RadioCapabilities flex;
    flex.canTransmit = true;
    flex.hasSelectableMicInputs = true;
    check("disconnected route is unknown",
          classifyTxAudioPath(false, flex, false, u"MIC"), TxAudioPathBlock::None);
    for (QStringView source : {QStringView(u"MIC"), QStringView(u"BAL"),
                               QStringView(u"LINE"), QStringView(u"ACC"),
                               QStringView(u"")}) {
        check("Flex non-PC input bypasses client DSP",
              classifyTxAudioPath(true, flex, true, source), TxAudioPathBlock::MicInput);
    }
    check("Flex PC input remains available with PC Audio off",
          classifyTxAudioPath(true, flex, false, u"PC"), TxAudioPathBlock::None);
    check("Flex PC input remains available with PC Audio on",
          classifyTxAudioPath(true, flex, true, u"PC"), TxAudioPathBlock::None);
    check("Flex radio mic is still blocked with PC Audio off",
          classifyTxAudioPath(true, flex, false, u"MIC"), TxAudioPathBlock::MicInput);

    RadioCapabilities seam;
    seam.canTransmit = true;
    seam.takesTxAudioOverSeam = true;
    check("seam audio requires PC Audio",
          classifyTxAudioPath(true, seam, false, u"PC"), TxAudioPathBlock::PcAudio);
    check("seam audio accepts PC Audio",
          classifyTxAudioPath(true, seam, true, u"MIC"), TxAudioPathBlock::None);
    seam.hostModulates = true;
    check("host-modulated audio is not blocked",
          classifyTxAudioPath(true, seam, false, u"MIC"), TxAudioPathBlock::None);
    seam.hostModulates = false;
    seam.canTransmit = false;
    check("receive-only backend is not blocked",
          classifyTxAudioPath(true, seam, false, u"MIC"), TxAudioPathBlock::None);

    // No family names: the declared capabilities determine the policy.
    seam.canTransmit = true;
    seam.hasSelectableMicInputs = true;
    check("seam refusal takes precedence when both capabilities are present",
          classifyTxAudioPath(true, seam, false, u"MIC"), TxAudioPathBlock::PcAudio);
    check("selectable input still applies once seam audio is enabled",
          classifyTxAudioPath(true, seam, true, u"MIC"), TxAudioPathBlock::MicInput);
    RadioCapabilities other;
    other.canTransmit = true;
    check("backend without either routing restriction is available",
          classifyTxAudioPath(true, other, false, u"MIC"), TxAudioPathBlock::None);

    // No capture device on the computer (#7078). Host-modulated seam backend
    // (HL2 shape): the PC is the only TX audio source.
    RadioCapabilities hostSeam;
    hostSeam.canTransmit = true;
    hostSeam.takesTxAudioOverSeam = true;
    hostSeam.hostModulates = true;
    check("host-modulated seam audio with an input device is not blocked",
          classifyTxAudioPath(true, hostSeam, true, u"PC", false), TxAudioPathBlock::None);
    check("host-modulated seam audio without an input device is reported",
          classifyTxAudioPath(true, hostSeam, true, u"PC", true),
          TxAudioPathBlock::NoInputDevice);
    check("host-modulated missing input is reported whatever the mic selection",
          classifyTxAudioPath(true, hostSeam, true, u"MIC", true),
          TxAudioPathBlock::NoInputDevice);
    check("host-modulated missing input is silent with PC Audio off",
          classifyTxAudioPath(true, hostSeam, false, u"PC", true), TxAudioPathBlock::None);
    check("host-modulated missing input is silent while disconnected",
          classifyTxAudioPath(false, hostSeam, true, u"PC", true), TxAudioPathBlock::None);
    RadioCapabilities hostMicSet = hostSeam;
    hostMicSet.hasSelectableMicInputs = true;
    check("host-modulated radio mic selection bypasses AetherTX",
          classifyTxAudioPath(true, hostMicSet, true, u"MIC", false), TxAudioPathBlock::MicInput);
    check("host-modulated radio mic selection needs no computer input device",
          classifyTxAudioPath(true, hostMicSet, true, u"MIC", true), TxAudioPathBlock::MicInput);
    check("host-modulated PC selection with inputs declared is not blocked",
          classifyTxAudioPath(true, hostMicSet, true, u"PC", false), TxAudioPathBlock::None);
    check("host-modulated PC selection with inputs declared reports a missing input",
          classifyTxAudioPath(true, hostMicSet, true, u"PC", true),
          TxAudioPathBlock::NoInputDevice);
    hostSeam.canTransmit = false;
    check("receive-only host-modulated backend is not blocked without an input",
          classifyTxAudioPath(true, hostSeam, true, u"PC", true), TxAudioPathBlock::None);
    RadioCapabilities hostNoSeam;
    hostNoSeam.canTransmit = true;
    hostNoSeam.hostModulates = true;
    check("host-modulated backend without seam audio ignores a missing input",
          classifyTxAudioPath(true, hostNoSeam, true, u"PC", true), TxAudioPathBlock::None);

    // Seam audio on a radio that modulates itself (networked Icom shape).
    RadioCapabilities radioSeam;
    radioSeam.canTransmit = true;
    radioSeam.takesTxAudioOverSeam = true;
    check("seam audio without an input device is reported",
          classifyTxAudioPath(true, radioSeam, true, u"PC", true),
          TxAudioPathBlock::NoInputDevice);
    check("PC Audio off still wins over a missing input",
          classifyTxAudioPath(true, radioSeam, false, u"PC", true),
          TxAudioPathBlock::PcAudio);
    radioSeam.hasSelectableMicInputs = true;
    check("a radio mic selection still wins over a missing input",
          classifyTxAudioPath(true, radioSeam, true, u"MIC", true),
          TxAudioPathBlock::MicInput);
    check("PC mic selection with a missing input is reported",
          classifyTxAudioPath(true, radioSeam, true, u"PC", true),
          TxAudioPathBlock::NoInputDevice);

    // Flex shape: TX audio is not taken over the seam, so a missing local
    // input never changes the outcome.
    for (QStringView source : {QStringView(u"MIC"), QStringView(u"PC")}) {
        for (bool pcOn : {false, true}) {
            const TxAudioPathBlock expected = classifyTxAudioPath(true, flex, pcOn, source);
            check("Flex outcome is unchanged by a missing input",
                  classifyTxAudioPath(true, flex, pcOn, source, true), expected);
        }
    }
    check("Flex PC input with a missing input device is not blocked",
          classifyTxAudioPath(true, flex, true, u"PC", true), TxAudioPathBlock::None);
    check("backend without routing restrictions ignores a missing input",
          classifyTxAudioPath(true, other, true, u"PC", true), TxAudioPathBlock::None);

    const auto checkBool = [&failures](const char* name, bool actual, bool expected) {
        const bool passed = actual == expected;
        std::printf("%s %s\n", passed ? "PASS" : "FAIL", name);
        if (!passed) {
            ++failures;
        }
    };

    // Which NoInputDevice text is shown.
    // HL2 shape: micSelection is forced to PC. Icom shape: it stays "MIC".
    RadioCapabilities hl2;
    hl2.canTransmit = true;
    hl2.takesTxAudioOverSeam = true;
    hl2.hostModulates = true;
    RadioCapabilities icom;
    icom.canTransmit = true;
    icom.takesTxAudioOverSeam = true;

    // Which NoInputDevice text is shown.
    checkBool("host-modulated radio gets the no-voice-RF wording",
              noInputDeviceWording(hl2) == NoInputDeviceWording::NoVoiceRf, true);
    checkBool("radio-modulated seam radio gets the no-computer-voice wording",
              noInputDeviceWording(icom) == NoInputDeviceWording::NoComputerVoice, true);

    // Whether a device change retries capture; the Icom must too (#7078).
    checkBool("HL2 retries capture", txCaptureRetryWanted(true, hl2, true, u"PC"), true);
    checkBool("networked Icom with PC Audio on retries capture with mic MIC",
              txCaptureRetryWanted(true, icom, true, u"MIC"), true);
    checkBool("networked Icom with PC Audio off opens no capture",
              txCaptureRetryWanted(true, icom, false, u"MIC"), false);
    checkBool("host-modulated seam retries even with the setting off",
              txCaptureRetryWanted(true, hl2, false, u"MIC"), true);
    RadioCapabilities icomRx = icom;
    icomRx.canTransmit = false;
    checkBool("receive-only seam radio opens no capture",
              txCaptureRetryWanted(true, icomRx, true, u"MIC"), false);
    checkBool("disconnected radio opens no capture",
              txCaptureRetryWanted(false, icom, true, u"PC"), false);
    // Flex: unchanged, the PC mic selection alone decides.
    for (bool pcOn : {false, true}) {
        checkBool("Flex PC mic retries capture", txCaptureRetryWanted(true, flex, pcOn, u"PC"),
                  true);
        checkBool("Flex radio mic opens no capture",
                  txCaptureRetryWanted(true, flex, pcOn, u"MIC"), false);
    }

    // Back to PC after a radio mic: the HL2 has no Flex stream to wait for.
    checkBool("host-modulated radio restarts capture on the change back to PC",
              txCaptureStartOnMicSelection(true, hl2, true, false), true);
    checkBool("host-modulated radio does not retry on an unchanged selection",
              txCaptureStartOnMicSelection(true, hl2, false, false), false);
    checkBool("host-modulated radio opens no capture while disconnected",
              txCaptureStartOnMicSelection(false, hl2, true, false), false);
    RadioCapabilities hl2Rx = hl2;
    hl2Rx.canTransmit = false;
    checkBool("receive-only host-modulated radio opens no capture",
              txCaptureStartOnMicSelection(true, hl2Rx, true, false), false);
    checkBool("Flex with a TX stream starts capture on PC",
              txCaptureStartOnMicSelection(true, flex, false, true), true);
    checkBool("Flex without a TX stream does not start capture",
              txCaptureStartOnMicSelection(true, flex, true, false), false);
    checkBool("networked Icom without a TX stream is left to its capabilities",
              txCaptureStartOnMicSelection(true, icom, true, false), false);
    checkBool("Flex connectors offer the mic boost", micBoostSelectable(flex), true);
    checkBool("networked Icom offers no mic boost", micBoostSelectable(icom), false);
    RadioCapabilities hl2Codec;
    hl2Codec.hasSelectableMicInputs = true;
    hl2Codec.micInputSet = RadioCapabilities::MicInputSet{{QStringLiteral("PC"), QStringLiteral("MIC")}};
    checkBool("a declared input set without a boost offers none", micBoostSelectable(hl2Codec), false);
    hl2Codec.micInputSet->hasMicBoost = true;
    checkBool("a declared input set with a boost offers it", micBoostSelectable(hl2Codec), true);
    hl2Codec.hasSelectableMicInputs = false;
    checkBool("no selectable inputs: no boost, whatever the set says",
              micBoostSelectable(hl2Codec), false);
    return failures == 0 ? 0 : 1;
}
