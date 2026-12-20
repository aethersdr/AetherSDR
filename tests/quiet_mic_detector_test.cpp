#include "core/QuietMicDetector.h"
#include "gui/TxAudioPathPolicy.h"

#include <cstdio>
#include <vector>

using namespace AetherSDR;

// Which keyed microphone audio is told to the operator as too quiet, and that
// it is told once per transmission. No audio device, no radio, no socket.
namespace {

int failures = 0;

void check(const char* name, bool passed)
{
    std::printf("%s %s\n", passed ? "PASS" : "FAIL", name);
    if (!passed) {
        ++failures;
    }
}

constexpr int kBlockMs = 50;

// A fake capture meter: one 50 ms peak after another. Returns the notices.
std::vector<float> run(QuietMicDetector& detector, float peakDbfs, int ms,
                       TxAudioSource source = TxAudioSource::Microphone, bool keyed = true)
{
    std::vector<float> notices;
    for (int elapsed = 0; elapsed < ms; elapsed += kBlockMs) {
        if (const auto peak = detector.addBlock(peakDbfs, kBlockMs, source, keyed)) {
            notices.push_back(*peak);
        }
    }
    return notices;
}

void testDetection()
{
    {
        QuietMicDetector d;
        check("no verdict before 3 s of keyed audio", run(d, -38.0f, 2950).empty());
        const auto notices = run(d, -38.0f, 50);
        check("a quiet microphone is told at 3 s",
              notices.size() == 1 && notices.front() == -38.0f);
        check("and only once in that transmission", run(d, -38.0f, 60000).empty());
        d.transmitEnded();
        check("the next transmission is told again", run(d, -38.0f, 10000).size() == 1);
        run(d, -38.0f, 50, TxAudioSource::Microphone, false);
        check("an unkeyed block ends the transmission too", run(d, -38.0f, 10000).size() == 1);
    }
    {
        QuietMicDetector d;
        check("normal speech is not told", run(d, -12.0f, 30000).empty());
    }
    {
        QuietMicDetector d;
        check("the threshold itself is not quiet", run(d, kQuietMicPeakDbfs, 5000).empty());
        d.transmitEnded();
        check("just under the threshold is quiet", run(d, kQuietMicPeakDbfs - 0.1f, 5000).size() == 1);
    }
    {
        QuietMicDetector d;
        run(d, -60.0f, 1500);
        run(d, -10.0f, 50);
        check("one loud word in the window clears it", run(d, -60.0f, 10000).empty());
    }
    {
        QuietMicDetector d;
        run(d, -38.0f, 2000);
        run(d, -38.0f, 50, TxAudioSource::Microphone, false);
        check("time from before an unkey does not count", run(d, -38.0f, 2950).empty());
    }
    {
        QuietMicDetector d;
        check("an unkeyed microphone is never told",
              run(d, -38.0f, 30000, TxAudioSource::Microphone, false).empty());
    }
    {
        QuietMicDetector d;
        check("TCI/DAX audio is never told",
              run(d, -38.0f, 30000, TxAudioSource::ClientLeveled).empty());
        check("a test tone or beacon is never told",
              run(d, -38.0f, 30000, TxAudioSource::EngineGenerated).empty());
        check("and neither counts toward the microphone's 3 s", run(d, -38.0f, 2950).empty());
    }
}

void testRouting()
{
    RadioCapabilities hl2;
    hl2.canTransmit = true;
    hl2.takesTxAudioOverSeam = true;
    hl2.hostModulates = true;
    RadioCapabilities icom;
    icom.canTransmit = true;
    icom.takesTxAudioOverSeam = true;
    RadioCapabilities flex;
    flex.canTransmit = true;
    flex.hasSelectableMicInputs = true;
    RadioCapabilities receiveOnly = hl2;
    receiveOnly.canTransmit = false;

    check("Flex with PC selected", computerMicFeedsTransmit(flex, u"PC", false, true, false));
    check("Flex with its own mic is not", !computerMicFeedsTransmit(flex, u"MIC", false, true, false));
    check("Flex with DAX TX is not", !computerMicFeedsTransmit(flex, u"PC", true, true, false));
    check("a playing voice keyer is not", !computerMicFeedsTransmit(flex, u"PC", false, true, true));
    check("HL2 whatever the mic selection", computerMicFeedsTransmit(hl2, u"MIC", false, false, false));
    check("HL2 with DAX TX is not", !computerMicFeedsTransmit(hl2, u"PC", true, true, false));
    RadioCapabilities hl2Codec = hl2;
    hl2Codec.hasSelectableMicInputs = true;
    check("HL2+ with the codec MIC selected is not",
          !computerMicFeedsTransmit(hl2Codec, u"MIC", false, true, false));
    check("HL2+ with PC selected", computerMicFeedsTransmit(hl2Codec, u"PC", false, true, false));
    check("Icom with PC Audio on", computerMicFeedsTransmit(icom, u"MIC", false, true, false));
    check("Icom with PC Audio off is not", !computerMicFeedsTransmit(icom, u"MIC", false, false, false));
    check("RADE encodes the microphone", computerMicFeedsTransmit(flex, u"MIC", true, true, false, true));
    check("receive-only is not", !computerMicFeedsTransmit(receiveOnly, u"PC", false, true, false));
}

} // namespace

int main()
{
    testDetection();
    testRouting();
    return failures == 0 ? 0 : 1;
}
