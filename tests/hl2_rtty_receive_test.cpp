// HL2 RTTY receive (#8169): the dial is the mark, space is Shift below it in RF,
// and the audio is lower sideband with mark at Mark and space at Mark + Shift,
// as SpectrumWidget draws and RttyDecoder listens. The backend's own pushes
// (mode, filter, shift) drive a real Hl2RxDsp/WDSP chain; tones are counted in
// its audio. Offline and socket-free: no connectRadio(), nothing keyed.

#include "TestSettingsProfile.h"
#include "core/backends/RestoredRadioState.h"
#include "core/backends/SliceDelta.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/Hl2RxDsp.h"

#include <QCoreApplication>
#include <QJsonObject>

#include <cmath>
#include <complex>
#include <cstdio>
#include <optional>
#include <utility>
#include <vector>

namespace AetherSDR::hl2 {
// Reuses the existing Hl2RxDsp friend to read the mode the backend pushed.
struct Hl2SpectrumRateTestAccess {
    static WdspChannel::Mode mode(const Hl2RxDsp& dsp) { return dsp.m_config.mode; }
};
struct Hl2RttyReceiveTestAccess {
    static void attachDsp(Hl2Backend& b, Hl2RxDsp* dsp) { b.rx(0)->dsp = dsp; }
    static std::pair<double, double> dspFilterHz(const Hl2Backend& b)
    {
        return b.dspFilterHz(*b.rx(0));
    }
    static double shiftHz(const Hl2Backend& b) { return b.rxShiftHz(*b.rx(0)); }
    static double ncoHz(const Hl2Backend& b) { return b.rx(0)->ncoHz; }
    static std::pair<int, int> markShiftAfterMemory(const Hl2Backend& b, int mark, int shift)
    {
        Hl2Backend::Receiver r;
        r.sliceFreqHz = r.ncoHz = 14'080'000.0;
        r.mode = QStringLiteral("RTTY");
        r.filterLowHz = -285;
        r.filterHighHz = 115;
        r.rttyMarkHz = mark;
        r.rttyShiftHz = shift;
        const std::optional<Hl2Backend::Receiver> back =
            b.receiverFromMemory(Hl2Backend::receiverMemoryJson(r));
        return back ? std::pair{back->rttyMarkHz, back->rttyShiftHz} : std::pair{-1, -1};
    }
    static std::pair<int, int> markShiftOfPanadapterSeed(int mark, int shift)
    {
        Hl2Backend::Receiver first;
        first.mode = QStringLiteral("RTTY");
        first.filterLowHz = -965;
        first.filterHighHz = 115;
        first.rttyMarkHz = mark;
        first.rttyShiftHz = shift;
        const Hl2Backend::Receiver seed = Hl2Backend::panadapterSeed(first);
        return seed.mode == first.mode && seed.filterLowHz == -965
            ? std::pair{seed.rttyMarkHz, seed.rttyShiftHz} : std::pair{-1, -1};
    }
};
} // namespace AetherSDR::hl2

using namespace AetherSDR;
using namespace AetherSDR::hl2;
using A = Hl2RttyReceiveTestAccess;

namespace {

int g_failures = 0;
void check(bool cond, const char* what)
{
    std::printf("  %s  %s\n", cond ? "ok  " : "FAIL", what);
    if (!cond) {
        ++g_failures;
    }
}

constexpr double kPi = 3.14159265358979323846;
constexpr int kRate = 48000;     // input and audio, so Hz map 1:1
constexpr int kBlock = 1024;
constexpr double kNcoHz = 10'000'000.0;
constexpr double kDialHz = 10'002'000.0;   // the dial sits 2 kHz above the NCO

struct Tone {
    double hz = -1.0;
    double rms = 0.0;
};

// Strongest audio frequency between 100 Hz and 4 kHz, 1 Hz grid.
double dominantHz(const std::vector<float>& mono)
{
    double bestHz = -1.0;
    double bestMag = -1.0;
    for (double f = 100.0; f <= 4000.0; f += 1.0) {
        const std::complex<double> step = std::polar(1.0, -2.0 * kPi * f / kRate);
        std::complex<double> rot(1.0, 0.0);
        std::complex<double> acc(0.0, 0.0);
        for (const float s : mono) {
            acc += static_cast<double>(s) * rot;
            rot *= step;
        }
        if (std::norm(acc) > bestMag) {
            bestMag = std::norm(acc);
            bestHz = f;
        }
    }
    return bestHz;
}

// A carrier at `rfHz`. The HPSDR wire is the conjugate of the analytic sign:
// a tone ABOVE the NCO is a NEGATIVE wire offset (see hl2_shift_test).
Tone play(Hl2RxDsp& dsp, double rfHz)
{
    QCoreApplication::processEvents();   // deliver the backend's queued pushes
    std::vector<float> audio;
    QObject::connect(&dsp, &Hl2RxDsp::audioReady, &dsp,
                     [&audio](const std::vector<float>& stereo) {
        for (std::size_t k = 0; k + 1 < stereo.size(); k += 2) {
            audio.push_back(stereo[k]);
        }
    });
    constexpr int kWarmBlocks = 24;
    constexpr int kMeasureBlocks = 12;
    const double dp = 2.0 * kPi * -(rfHz - kNcoHz) / kRate;
    double phase = 0.0;
    for (int b = 0; b < kWarmBlocks + kMeasureBlocks; ++b) {
        std::vector<std::complex<float>> iq(kBlock);
        for (auto& v : iq) {
            v = {static_cast<float>(0.25 * std::cos(phase)),
                 static_cast<float>(0.25 * std::sin(phase))};
            phase = std::fmod(phase + dp, 2.0 * kPi);
        }
        if (b == kWarmBlocks) {
            audio.clear();
        }
        dsp.processIqBlock(iq);
    }
    QObject::disconnect(&dsp, &Hl2RxDsp::audioReady, nullptr, nullptr);
    Tone t;
    t.hz = dominantHz(audio);
    double sum = 0.0;
    for (const float s : audio) {
        sum += static_cast<double>(s) * s;
    }
    t.rms = audio.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(audio.size()));
    return t;
}

bool near(double a, double b, double tol) { return std::abs(a - b) <= tol; }

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("hl2-rtty-receive-test"));
    if (!profile.isValid()) {
        std::fprintf(stderr, "Cannot create isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    std::printf("\n  HL2 RTTY receive geometry (#8169)\n\n");

    Hl2RxDsp dsp;
    Hl2RxDsp::Config cfg;
    cfg.inputSampleRateHz = kRate;
    cfg.audioSampleRateHz = kRate;
    cfg.dspBlockSize = kBlock;
    cfg.fftSize = 256;
    cfg.agcMode = 0;               // linear: compare tone levels, not AGC
    cfg.maximumAgcGainDb = 40.0;
    cfg.blockForOutput = true;
    std::string err;
    check(dsp.configure(cfg, &err), "Hl2RxDsp configures (USB, AGC off)");

    Hl2Backend backend;
    A::attachDsp(backend, &dsp);
    SliceDelta last;
    QObject::connect(&backend, &IRadioBackend::sliceChanged, &backend,
                     [&last](int, const SliceDelta& d) { last = d; });

    backend.setSliceFrequency(0, kDialHz);
    check(A::ncoHz(backend) == kNcoHz, "setup: the dial is 2 kHz above an unmoved NCO");
    backend.setSliceMode(0, QStringLiteral("RTTY"));
    QCoreApplication::processEvents();

    check(last.mode && *last.mode == QLatin1String("RTTY"),
          "the slice keeps reporting RTTY, so the decoder pane opens");
    check(last.filterLow && last.filterHigh && *last.filterLow == -285 && *last.filterHigh == 115,
          "the RTTY passband is -285..+115 Hz about the mark");
    check(last.rttyMark && *last.rttyMark == 2125 && last.rttyShift && *last.rttyShift == 170,
          "Mark 2125 and Shift 170 are published");
    check(Hl2SpectrumRateTestAccess::mode(dsp) == WdspChannel::Mode::Digl,
          "RTTY demodulates as WDSP DIGL (lower sideband)");
    const auto [dspLo, dspHi] = A::dspFilterHz(backend);
    std::printf("  dsp filter %.0f..%.0f Hz, shift %.0f Hz\n", dspLo, dspHi,
                A::shiftHz(backend));
    check(dspLo == -2410.0 && dspHi == -2010.0, "the demodulator filter is -2410..-2010 Hz");
    check(A::shiftHz(backend) == 2000.0 + 2125.0,
          "the detector's zero sits a mark above the dial");

    const Tone mark = play(dsp, kDialHz);
    const Tone space = play(dsp, kDialHz - 170.0);
    const Tone above = play(dsp, kDialHz + 170.0);
    const Tone far850 = play(dsp, kDialHz - 850.0);
    std::printf("  mark -> %.0f Hz rms %.5f, space -> %.0f Hz rms %.5f\n",
                mark.hz, mark.rms, space.hz, space.rms);
    std::printf("  170 Hz above the dial rms %.5f, 850 Hz below rms %.5f\n",
                above.rms, far850.rms);
    check(near(mark.hz, 2125.0, 5.0), "a carrier on the dial (mark) plays at 2125 Hz");
    check(near(space.hz, 2295.0, 5.0), "a carrier 170 Hz below it (space) plays at 2295 Hz");
    check(space.rms > 0.5 * mark.rms && space.rms < 2.0 * mark.rms,
          "mark and space pass at comparable level");
    check(above.rms < 0.1 * mark.rms, "a carrier 170 Hz ABOVE the dial is rejected");
    check(far850.rms < 0.1 * mark.rms, "at 170 Hz shift, a tone 850 Hz below is outside");

    // Mark follows the operator.
    check(backend.requestSliceControl(0, {SliceControlRequest::Field::RttyMark, 2000})
              == ReceiveDispatch::Dispatched,
          "the HL2 accepts an RTTY Mark");
    check(last.rttyMark && *last.rttyMark == 2000, "and publishes Mark 2000");
    const Tone mark2 = play(dsp, kDialHz);
    const Tone space2 = play(dsp, kDialHz - 170.0);
    std::printf("  Mark 2000: mark -> %.0f Hz, space -> %.0f Hz\n", mark2.hz, space2.hz);
    check(near(mark2.hz, 2000.0, 5.0), "after Mark 2000 the dial plays at 2000 Hz");
    check(near(space2.hz, 2170.0, 5.0), "and space at 2170 Hz");

    // 850 Hz shift widens a passband that no longer holds space.
    check(backend.requestSliceControl(0, {SliceControlRequest::Field::RttyShift, 850})
              == ReceiveDispatch::Dispatched,
          "the HL2 accepts an RTTY Shift");
    check(last.rttyShift && *last.rttyShift == 850, "and publishes Shift 850");
    check(last.filterLow && last.filterHigh && *last.filterLow == -965 && *last.filterHigh == 115,
          "the passband widens to -965..+115 Hz for 850 Hz shift");
    const Tone mark3 = play(dsp, kDialHz);
    const Tone space3 = play(dsp, kDialHz - 850.0);
    std::printf("  Shift 850: mark -> %.0f Hz rms %.5f, space -> %.0f Hz rms %.5f\n",
                mark3.hz, mark3.rms, space3.hz, space3.rms);
    check(near(mark3.hz, 2000.0, 5.0), "with 850 Hz shift the mark still plays at 2000 Hz");
    check(near(space3.hz, 2850.0, 5.0), "and space 850 Hz below plays at 2850 Hz");
    check(space3.rms > 0.5 * mark3.rms && space3.rms < 2.0 * mark3.rms,
          "both 850 Hz-shift tones pass at comparable level");

    // Back to 170 Hz: the 850 Hz default follows the shift down again.
    check(backend.requestSliceControl(0, {SliceControlRequest::Field::RttyShift, 170})
              == ReceiveDispatch::Dispatched,
          "the HL2 accepts Shift 170 again");
    check(last.filterLow && last.filterHigh && *last.filterLow == -285 && *last.filterHigh == 115,
          "the 850 Hz default passband narrows to -285..+115 Hz for 170 Hz shift");
    // A passband the operator chose is kept while it still holds both tones.
    backend.setSliceFilter(0, -400, 200);
    QCoreApplication::processEvents();
    check(backend.requestSliceControl(0, {SliceControlRequest::Field::RttyShift, 200})
              == ReceiveDispatch::Dispatched,
          "the HL2 accepts Shift 200");
    check(last.filterLow && last.filterHigh && *last.filterLow == -400 && *last.filterHigh == 200,
          "an operator's -400..+200 Hz passband survives a shift it still holds");

    // Leaving RTTY drops the mark offset.
    backend.setSliceMode(0, QStringLiteral("USB"));
    QCoreApplication::processEvents();
    check(A::shiftHz(backend) == 2000.0, "in USB the detector's zero is the dial again");
    A::attachDsp(backend, nullptr);

    // Restore: RTTY comes back, and a passband that misses the mark is replaced.
    {
        Hl2Backend restore;
        RestoredRadioState doc;
        doc.mode = QStringLiteral("RTTY");
        doc.filterLowHz = -965.0;
        doc.filterHighHz = 115.0;
        restore.applyRestoredState(doc);
        const RestoredRadioState& kept = restore.restoredStateForTest();
        check(kept.mode == QLatin1String("RTTY") && kept.filterLowHz == -965.0
                  && kept.filterHighHz == 115.0,
              "a session saved in RTTY restores RTTY and its passband");
        doc.filterLowHz = -3000.0;
        doc.filterHighHz = -150.0;
        restore.applyRestoredState(doc);
        check(restore.restoredStateForTest().filterLowHz == -285.0
                  && restore.restoredStateForTest().filterHighHz == 115.0,
              "a restored RTTY passband that misses the mark falls back to -285..+115");
        check(A::markShiftAfterMemory(restore, 1955, 850) == std::pair{1955, 850},
              "a receiver's Mark and Shift survive its session memory");
        check(A::markShiftAfterMemory(restore, 9999, 170) == std::pair{2125, 170},
              "an out-of-range stored Mark falls back to 2125");
    }
    check(A::markShiftOfPanadapterSeed(1955, 850) == std::pair{1955, 850},
          "a new panadapter's receiver starts on the first one's Mark and Shift");

    if (g_failures == 0) {
        std::printf("\nhl2_rtty_receive_test: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
