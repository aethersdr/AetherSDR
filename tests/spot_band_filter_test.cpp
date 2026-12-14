// SpotHub Spot List: the Band column and the "Bands:" checkboxes (#7742).
//
// Before #7742 the column used its own HF + 2 m list and the checkboxes a fixed
// 160m..6m list. A 2 m spot was filed under "2m" with no checkbox, and a 70 cm
// spot was filed under no band at all (BandFilterProxy always shows those), so
// a Flex user had no way to hide either. These checks pin the one rule that
// fixes it: every band the column can show has a checkbox. They also pin the
// HF filing to what it was, and 60 m's wide span.
//
// Pure functions over constexpr data: no widgets, no event loop.

#include "gui/SpotBands.h"
#include "models/BandDefs.h"

#include <QCoreApplication>
#include <QSet>
#include <QString>
#include <QStringList>

#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;
int g_total = 0;

void report(const char* label, bool ok)
{
    ++g_total;
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", label);
    if (!ok)
        ++g_failed;
}

bool bandIs(double freqMhz, const char* want)
{
    return SpotBands::bandForFrequency(freqMhz) == QLatin1String(want);
}

// SpotHub's own list before #7742, kept here so the HF filing is compared
// against what users had.
struct OldBand { const char* name; double low; double high; };
constexpr OldBand kOldHf[] = {
    {"160m", 1.8, 2.0}, {"80m", 3.5, 4.0}, {"60m", 5.0, 5.5}, {"40m", 7.0, 7.3},
    {"30m", 10.1, 10.15}, {"20m", 14.0, 14.35}, {"17m", 18.068, 18.168},
    {"15m", 21.0, 21.45}, {"12m", 24.89, 24.99}, {"10m", 28.0, 29.7},
    {"6m", 50.0, 54.0},
};

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    const QStringList boxes = SpotBands::filterBands();
    const QSet<QString> boxSet(boxes.cbegin(), boxes.cend());

    // ── The bands #7742 was about ────────────────────────────────────────────
    report("a 2 m spot (144.300) is filed under 2m", bandIs(144.300, "2m"));
    report("a 70 cm spot (432.100) is filed under 440", bandIs(432.100, "440"));
    report("a 4 m spot (70.200) is filed under 4m", bandIs(70.200, "4m"));
    report("a 1.25 m spot (222.100) is filed under 1.25m", bandIs(222.100, "1.25m"));
    report("a 23 cm spot (1296.100) is filed under 23cm", bandIs(1296.100, "23cm"));
    report("2m has a checkbox", boxSet.contains(QStringLiteral("2m")));
    report("440 has a checkbox", boxSet.contains(QStringLiteral("440")));

    // ── The rule: every band the column can show has a checkbox ──────────────
    // Walk both edges and the middle of every kBands entry, plus 60 m's wide
    // span: whatever band comes back must be one a checkbox can hide.
    bool everyBandHasBox = true;
    for (const BandDef& b : kBands) {
        for (double f : {b.lowMhz, b.highMhz, (b.lowMhz + b.highMhz) / 2.0}) {
            const QString band = SpotBands::bandForFrequency(f);
            if (band.isEmpty() || !boxSet.contains(band)) {
                std::printf("       %.4f MHz -> '%s' has no checkbox\n", f,
                            qPrintable(band));
                everyBandHasBox = false;
            }
        }
    }
    for (double f : {5.0, 5.25, 5.5})
        if (!boxSet.contains(SpotBands::bandForFrequency(f)))
            everyBandHasBox = false;
    report("every band the Band column can show has a checkbox", everyBandHasBox);
    report("no band has two checkboxes", boxSet.size() == boxes.size());

    // ── HF is filed exactly as before ────────────────────────────────────────
    // Same names, so the stored SpotBandFilter_<band> settings still apply.
    bool hfSame = true;
    for (const OldBand& o : kOldHf) {
        for (double f : {o.low, o.high, (o.low + o.high) / 2.0}) {
            if (!bandIs(f, o.name)) {
                std::printf("       %.4f MHz -> '%s', was '%s'\n", f,
                            qPrintable(SpotBands::bandForFrequency(f)), o.name);
                hfSame = false;
            }
        }
        if (!boxSet.contains(QString::fromLatin1(o.name)))
            hfSame = false;
    }
    report("160m..6m spots are filed under the same bands as before, edges included",
           hfSame);

    // ── 60 m keeps its wide span ─────────────────────────────────────────────
    // kBands' 60m is the FCC channel range and gates PTT (#4723); other
    // countries' 60 m spots must still be filed under 60m.
    report("a UK 60 m spot (5.262) is filed under 60m", bandIs(5.262, "60m"));
    report("a US 60 m channel (5.3570) is filed under 60m", bandIs(5.357, "60m"));
    report("5.4500 is filed under 60m", bandIs(5.450, "60m"));

    // ── Out of every band: no band, so the spot is always shown ──────────────
    report("15.000 (between bands) is filed under no band", bandIs(15.000, ""));
    report("100.000 (FM broadcast) is filed under no band", bandIs(100.000, ""));
    report("never filed under GEN", !boxSet.contains(QStringLiteral("GEN"))
           && !bandIs(0.500, "GEN"));

    if (g_failed == 0) {
        std::printf("\nAll %d spot band filter checks passed.\n", g_total);
        return 0;
    }
    std::printf("\n%d of %d spot band filter checks failed.\n", g_failed, g_total);
    return 1;
}
