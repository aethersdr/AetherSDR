#include "core/IssueReport.h"
#include "core/SupportBundle.h"

#include <QString>
#include <QUrl>
#include <QUrlQuery>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) ++g_failed;
}

SupportBundle::SystemInfo sampleSys()
{
    SupportBundle::SystemInfo sys;
    sys.aetherVersion = "26.7.3";
    sys.qtVersion     = "6.6.2";
    sys.osName        = "Test OS";
    sys.kernelVersion = "1.2.3";
    sys.cpuArch       = "x86_64";
    sys.buildDate     = "Jan 1 2026";
    sys.cpu           = "Test CPU 9000 (x86_64; SSE42 AVX AVX2)";
    sys.ram           = "16384 MB";
    sys.gpu           = "Test GPU (auto)";
    return sys;
}

SupportBundle::RadioInfo sampleRadio()
{
    SupportBundle::RadioInfo radio;
    radio.connected       = true;
    radio.model           = "FLEX-6600";
    radio.serial          = "4424-1213-8600-7836";
    radio.firmware        = "4.1.5";
    radio.protocolVersion = "1.4.0.0";
    radio.callsign        = "W1AW";
    radio.ip              = "192.168.50.121";
    return radio;
}

// Acceptance: a planted secret in the log tail must NOT survive into the
// rendered body — redaction happens at the render boundary.
void testPlantedSecretIsRedacted()
{
    const QString logTail =
        "[12:00:00.000] INF aether.wan: access_token=SECRET123abcdefghijklmnop payload\n"
        "[12:00:00.100] INF aether.wan: refresh_token=RTOPSECRETdeadbeef0123456789\n"
        "[12:00:00.200] INF aether.wan: Authorization: Bearer TOPSECRETjwtheaderpayload\n"
        "[12:00:00.300] DBG aether.wan: application user_settings "
        "first_name=Pat last_name=Jensen\n"
        "[12:00:00.400] DBG aether.connection: gps "
        "lat=47.6205#lon=-122.3493#grid=CN87";

    const QString body = buildIssueReport(sampleSys(), sampleRadio(), logTail);

    report("planted access_token value is absent from body",
           !body.contains("SECRET123abcdefghijklmnop"));
    report("planted refresh_token value is absent from body",
           !body.contains("RTOPSECRETdeadbeef0123456789"));
    report("planted bearer token value is absent from body",
           !body.contains("TOPSECRETjwtheaderpayload"));
    report("SmartLink full name is absent from body",
           !body.contains("Pat") && !body.contains("Jensen"));
    report("GPS coordinates are absent from body",
           !body.contains("47.6205") && !body.contains("-122.3493"));
    report("redaction marker is present where a secret was",
           body.contains("***REDACTED***"));
    report("log block is fenced as ```text",
           body.contains("```text"));
}

// Serial and IP are PII and must be scrubbed even when they appear in the
// snapshot; callsign/model are public and kept.
void testRadioPiiScrubbedButPublicKept()
{
    const QString body = buildIssueReport(sampleSys(), sampleRadio(), QString());
    report("radio serial is redacted in body",
           !body.contains("4424-1213-8600-7836") &&
           body.contains("****-****-****-7836"));
    report("callsign is preserved",  body.contains("W1AW"));
    report("model is preserved",     body.contains("FLEX-6600"));
    report("firmware is preserved",  body.contains("4.1.5"));
}

// Empty tail => the log block is replaced by the omission note (URL-trim path).
void testOmittedLogNote()
{
    const QString body = buildIssueReport(sampleSys(), sampleRadio(), QString());
    report("empty tail omits the fenced block",
           !body.contains("```text"));
    report("empty tail substitutes the omission note",
           body.contains("Recent log omitted"));
}

// Body carries the sectioned snapshot and the bug placeholders.
void testSnapshotSectionsPresent()
{
    const QString body = buildIssueReport(sampleSys(), sampleRadio(), "line");
    report("What happened section present",  body.contains("### What happened?"));
    report("OS & version section present",   body.contains("### OS & version"));
    report("AetherSDR version filled in",    body.contains("26.7.3"));
    report("Qt version filled in",           body.contains("6.6.2"));
    report("specific privacy notice is present",
           body.contains("GPS coordinates")
           && body.contains("SmartLink account names"));
    report("points a crash reporter at the crash-report guide",
           body.contains("docs/debugging-crashes.md#for-users-what-to-attach-to-the-issue"));
}

// The bundle's system-info.json is the structured artifact that survives a
// user editing the mail body, so the CPU/RAM facts that decide
// hardware-dependent crash reports (#4986) must be pinned there — not only
// in the email text.
void testBundleSystemInfoJsonCarriesHardwareFacts()
{
    const QJsonObject obj = SupportBundle::systemInfoJson(sampleSys());
    report("json cpu carries the full model+features summary",
           obj.value("cpu").toString() == "Test CPU 9000 (x86_64; SSE42 AVX AVX2)");
    report("json keeps the bare arch string",
           obj.value("arch").toString() == "x86_64");
    report("json carries total RAM",
           obj.value("ram").toString() == "16384 MB");
    report("json carries the render GPU decision",
           obj.value("gpu").toString() == "Test GPU (auto)");
    report("json keeps the pre-existing os/kernel/version fields",
           obj.value("os").toString() == "Test OS"
           && obj.value("kernel").toString() == "1.2.3"
           && obj.value("aetherVersion").toString() == "26.7.3");
}

SupportBundle::RadioInfo sampleHl2Radio()
{
    SupportBundle::RadioInfo radio;
    radio.connected       = true;
    radio.model           = "Hermes-Lite 2";
    radio.serial          = "00:1C:C0:A2:13:DD";
    radio.firmware        = "75";
    radio.ip              = "192.168.50.77";
    radio.hl2.present     = true;
    radio.hl2.boardVariant = "AK4951 (HL2+ companion board)";
    radio.hl2.sampleRateHz = 192000;
    radio.hl2.receivers    = 2;
    radio.hl2.txModulator  = "wdsp-txa";
    radio.hl2.mode         = "USB, CWU";
    radio.hl2.droppedPackets = 12;
    radio.hl2.ep4Drops     = 0;
    radio.hl2.txFifoFault  = 1;
    radio.hl2.dspUnderruns = 3;
    radio.hl2.dspHeldDrops = 4;
    radio.hl2.dspFaults    = 0;
    radio.hl2.txModulatorFaultBlocks = 5;
    return radio;
}

// An HL2 report carries the Hermes-Lite 2 block with the facts the app holds.
void testHl2BlockPresent()
{
    const QString body = buildIssueReport(sampleSys(), sampleHl2Radio(), QString());
    report("HL2 section heading present",       body.contains("### Hermes-Lite 2\n"));
    report("gateware line",                     body.contains("- Gateware: 75\n"));
    report("board variant line",
           body.contains("- Board variant: AK4951 (HL2+ companion board)\n"));
    report("sample rate line",                  body.contains("- Sample rate: 192000 Hz\n"));
    report("receivers line",                    body.contains("- Receivers: 2\n"));
    report("TX path line",                      body.contains("- TX path: wdsp-txa\n"));
    report("mode line",                         body.contains("- Mode: USB, CWU\n"));
    report("dropped EP6 packets line",          body.contains("- Dropped EP6 packets: 12\n"));
    report("dropped EP4 packets line",          body.contains("- Dropped EP4 packets: 0\n"));
    report("TX pacing fault line",              body.contains("- TX pacing fault: yes\n"));
    report("DSP underruns line",                body.contains("- DSP pipeline underruns: 3\n"));
    report("DSP held-input drops line",
           body.contains("- DSP input blocks dropped (worker behind): 4\n"));
    report("DSP faults line",                  body.contains("- DSP processing faults: 0\n"));
    report("TX modulator fault blocks line",
           body.contains("- TX modulator fault blocks: 5\n"));
    report("HL2 section sits before OS & version",
           body.indexOf("### Hermes-Lite 2") >= 0
           && body.indexOf("### Hermes-Lite 2") < body.indexOf("### OS & version"));

    // Unreported values are left out, never printed as zero.
    SupportBundle::RadioInfo sparse = sampleHl2Radio();
    sparse.hl2 = SupportBundle::Hl2Info{};
    sparse.hl2.present = true;
    const QString sparseBody = buildIssueReport(sampleSys(), sparse, QString());
    report("unreported HL2 values are omitted",
           sparseBody.contains("### Hermes-Lite 2\n")
           && !sparseBody.contains("Sample rate")
           && !sparseBody.contains("Dropped EP6")
           && !sparseBody.contains("TX path"));
}

// No HL2 section for any other radio, and the report is exactly what it was:
// the HL2 fields on a Flex or disconnected radio are ignored.
void testHl2BlockAbsentElsewhere()
{
    const QString flex = buildIssueReport(sampleSys(), sampleRadio(), "line");
    report("Flex report has no HL2 section", !flex.contains("Hermes-Lite 2"));

    SupportBundle::RadioInfo flexWithStray = sampleRadio();
    flexWithStray.hl2.droppedPackets = 99;    // present stays false
    flexWithStray.hl2.sampleRateHz   = 48000;
    report("Flex report is byte-identical when hl2.present is false",
           buildIssueReport(sampleSys(), flexWithStray, "line") == flex);

    SupportBundle::RadioInfo none;
    const QString noRadio = buildIssueReport(sampleSys(), none, QString());
    report("no-radio report has no HL2 section", !noRadio.contains("Hermes-Lite 2"));

    SupportBundle::RadioInfo gone = sampleHl2Radio();
    gone.connected = false;
    report("disconnected radio gets no HL2 section",
           !buildIssueReport(sampleSys(), gone, QString()).contains("### Hermes-Lite 2"));
}

// Identifiers in the HL2 block and its MAC-shaped serial are scrubbed.
void testHl2MacRedacted()
{
    SupportBundle::RadioInfo radio = sampleHl2Radio();
    radio.hl2.mode = "USB 00:1C:C0:A2:13:DD 192.168.50.77";
    const QString body = buildIssueReport(sampleSys(), radio, QString());
    report("HL2 block preserves the public mode", body.contains("- Mode: USB "));
    report("HL2 MAC is absent from body",
           !body.contains("00:1C:C0:A2:13:DD") && !body.contains("A2:13"));
    report("HL2 serial keeps only its last octet",
           body.contains("**:**:**:**:**:DD"));
    report("radio IP is absent from body", !body.contains("192.168.50.77"));
}

QString queryValue(const QUrl& url, const char* key)
{
    return QUrlQuery(url).queryItemValue(QLatin1String(key), QUrl::FullyDecoded);
}

// The operator's text (#8076) replaces the placeholders and nothing else.
void testUserDescription()
{
    const QString blank = buildIssueReport(sampleSys(), sampleRadio(), "line");
    report("a blank description leaves the report unchanged",
           buildIssueReport(sampleSys(), sampleRadio(), "line", " \n ") == blank);
    report("without a description the placeholders stay",
           blank.contains("_Describe what went wrong") && blank.contains("1. _First step_"));

    const QString body = buildIssueReport(
        sampleSys(), sampleRadio(), "line",
        "### What happened?\nAudio stops on 20 m\naccess_token=SECRET123abcdefghijklmnop\n"
        "Radio at 192.168.50.121");
    report("the description is in the body", body.contains("Audio stops on 20 m"));
    report("the description replaces the placeholders",
           !body.contains("_Describe") && !body.contains("_First step_")
           && !body.contains("italic placeholders")
           && body.count("### What happened?") == 1);
    report("the generated sections still follow it",
           body.contains("docs/debugging-crashes.md") && body.contains("- Model: FLEX-6600")
           && body.contains("### OS & version") && body.contains("```text"));
    report("secrets in the description are redacted",
           !body.contains("SECRET123abcdefghijklmnop") && !body.contains("192.168.50.121"));

    // Through prepareIssueSubmission(), so both redaction passes run.
    const IssueSubmission s = prepareIssueSubmission(
        sampleSys(), {}, "line",
        "### Title: Audio stops on firmware 3.10.15.0\n"
        "Firmware 3.10.15.0, SmartSDR version: v4.1.5.0, firmware=1.4.0.0.\n"
        "Radio at 192.168.50.121, firmware at 10.0.0.7, version 1.2.3.4.5\n"
        "fw 192.168.50.1, build=52.1.2.3, version 10.0.0.8, firmware: 192.168.1.20, "
        "version 100.64.0.1, firmware=172.16.0.9\n"
        "See https://github.com/aethersdr/AetherSDR/issues/6101\n"
        "Mail me at op@example.com\n"
        "Forged \xEE\x80\x80" "0\xEE\x80\x81 marker");
    const QString linked = queryValue(s.url, "body");
    const QString linkedTitle = queryValue(s.url, "title");
    report("a four-part version after a version word survives",
           linked.contains("Firmware 3.10.15.0,") && linked.contains("version: v4.1.5.0")
               && linked.contains("firmware=1.4.0.0.") && !linked.contains("*.*.*. 0,"));
    report("an address after a version word is still redacted",
           !linked.contains("192.168.50.1,") && !linked.contains("52.1.2.3")
               && !linked.contains("10.0.0.8") && !linked.contains("192.168.1.20")
               && !linked.contains("100.64.0.1") && !linked.contains("172.16.0.9"));
    report("a version in the title survives",
           linkedTitle == "[bug] Audio stops on firmware 3.10.15.0");
    report("an address is still redacted, even after a version word with a gap",
           !linked.contains("192.168.50.121") && !linked.contains("10.0.0.7")
               && linked.contains("*.*.*. 121") && linked.contains("*.*.*. 7"));
    report("a five-part number is not held back as a version",
           !linked.contains("1.2.3.4.5"));
    report("every URL host in the description is still redacted",
           linked.contains("https://***REDACTED***/aethersdr/AetherSDR/issues/6101")
               && !linked.contains("https://github.com/aethersdr/AetherSDR/issues/6101"));
    report("an email in the description is still redacted", !linked.contains("op@example.com"));
    report("a pasted marker cannot stand in for a version",
           linked.contains("Forged 0 marker") && !linked.contains(QChar(0xE000)));
}

void testSubmissionTitle()
{
    const auto title = [](const SupportBundle::RadioInfo& radio, const QString& text) {
        return queryValue(prepareIssueSubmission(sampleSys(), radio, "line", text).url, "title");
    };
    report("default title names the radio, with no trailing dash",
           title(sampleRadio(), {}) == "[bug] FLEX-6600 v26.7.3");
    report("default title without a radio",
           title({}, {}) == "[bug] AetherSDR v26.7.3");
    report("heading title is used", title({}, "### Title: Audio stops\r\nBody") == "[bug] Audio stops");
    report("bold title is used", title({}, "\n**Title:** Audio stops\nBody") == "[bug] Audio stops");
    report("an existing [bug] prefix is not doubled",
           title({}, "Title: [bug] Audio stops") == "[bug] Audio stops");
    report("a title further down is left alone",
           title({}, "Body\nTitle: no") == "[bug] AetherSDR v26.7.3");
    report("a secret in the title is redacted",
           !title({}, "Title: fails at 192.168.50.121").contains("192.168.50"));

    const IssueSubmission s =
        prepareIssueSubmission(sampleSys(), {}, "line", "### Title: Audio stops\nBody text");
    report("the title line leaves the body",
           !queryValue(s.url, "body").contains("Title:")
           && queryValue(s.url, "body").contains("Body text"));
    report("no labels parameter", !QUrlQuery(s.url).hasQueryItem("labels"));
}

void testSubmissionEncodingAndLength()
{
    const QString tricky = "a+b & c=d #4 %41 100% \xC2\xB5";
    const IssueSubmission small = prepareIssueSubmission(sampleSys(), {}, "short log", tricky);
    report("reserved characters survive the link",
           queryValue(small.url, "body").contains(tricky)
           && small.url.toEncoded().contains("a%2Bb") && small.url.toEncoded().contains("%2541"));
    report("a report that fits keeps its log and leaves the clipboard alone",
           queryValue(small.url, "body").contains("short log") && small.clipboardText.isEmpty());

    const IssueSubmission longLog =
        prepareIssueSubmission(sampleSys(), {}, QString(9000, 'x'), "My words");
    report("a long log is dropped first, without using the clipboard",
           longLog.clipboardText.isEmpty()
           && queryValue(longLog.url, "body").contains("My words")
           && queryValue(longLog.url, "body").contains("Recent log omitted")
           && !queryValue(longLog.url, "body").contains("clipboard")
           && longLog.url.toEncoded().size() <= kIssueUrlMaxBytes);

    const QString essay = QString(9000, 'y');
    const IssueSubmission longText =
        prepareIssueSubmission(sampleSys(), {}, "short log", "Title: T\n" + essay);
    report("a long description goes to the clipboard whole",
           longText.clipboardText.contains(essay)
           && longText.clipboardText.contains("### OS & version"));
    report("and the short link asks for it to be pasted",
           queryValue(longText.url, "title") == "[bug] T"
           && queryValue(longText.url, "body").contains("Paste it here")
           && longText.url.toEncoded().size() <= kIssueUrlMaxBytes);
}

} // namespace

int main(int, char**)
{
    testPlantedSecretIsRedacted();
    testRadioPiiScrubbedButPublicKept();
    testOmittedLogNote();
    testSnapshotSectionsPresent();
    testBundleSystemInfoJsonCarriesHardwareFacts();
    testHl2BlockPresent();
    testHl2BlockAbsentElsewhere();
    testHl2MacRedacted();
    testUserDescription();
    testSubmissionTitle();
    testSubmissionEncodingAndLength();

    std::printf("\n%s\n", g_failed == 0 ? "ALL PASSED" : "FAILURES PRESENT");
    return g_failed == 0 ? 0 : 1;
}
