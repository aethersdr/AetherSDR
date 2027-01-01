// RadioModel + SimBackend integration: the invariants a demo <-> real backend swap
// has to hold (RFC #4288 / #4473).
//
// These are deliberately at the RadioModel level rather than inside SimBackend.
// sim_backend_test covers SimBackend on its own and passed throughout, yet three
// separate demo-breaking regressions shipped in the review round — every one of
// them lived in how the MODEL wires the backend, which a backend-only test cannot
// see:
//
//   R1  a backend swap must ANNOUNCE itself exactly once, because both rewirings
//       hang off that announcement: MainWindow rebinds the backend-owned seam
//       signals (audioFrameReady -> AudioEngine, the demo's ANF/NB and VFO/mode
//       forwards) and rebinds the PanadapterStream sinks. There were once two
//       signals for this — backendChanged and backendRebuilt — and each revision
//       emitted only one of them, so half the wiring dangled: first the pan sinks,
//       then (after the fix) the whole seam, leaving the demo with no RX audio.
//   R2  connecting the demo must not raise a connection error. The 10 s VITA-49
//       health watchdog asks "did UDP arrive on the pan stream?", which is
//       meaningless for a backend whose spectrum comes over the seam — it fired on
//       every demo connect and put the UI into an error state.
//   R3  the model observes exactly one lifecycle per session.

#include "models/PanadapterModel.h"
#include "models/RadioModel.h"
#include "core/RadioDiscovery.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/sim/SimBackend.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QEventLoop>
#include <QSignalSpy>
#include <QString>
#include <QTimer>
#include <QVector>

#include <cstdio>

using namespace AetherSDR;

static int g_failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++g_failures; }
    else     { std::fprintf(stderr, "[ OK ] %s\n", what); }
}

static void spin(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

// Match the selected Demo descriptor from the connection panel.
static RadioInfo demoInfo()
{
    RadioInfo i;
    i.name    = QStringLiteral("FLEX-6700");
    i.model   = SimBackend::demoModelName();
    i.serial  = SimBackend::demoSerial();
    i.family  = SimBackend::familyName();
    i.address = QHostAddress(QHostAddress::LocalHost);   // synthetic; never dialed
    i.port    = 4992;
    return i;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    RadioModel model;
    check(model.family() == QLatin1String("flex"), "starts on the Flex backend");
    check(dynamic_cast<SimBackend*>(model.backend()) == nullptr,
          "startup backend is not the simulator");

    QSignalSpy rebuiltSpy(&model, &RadioModel::backendRebuilt);
    QSignalSpy stateSpy(&model, &RadioModel::connectionStateChanged);
    QSignalSpy errSpy(&model, &RadioModel::connectionError);

    // ---- flex -> sim ----
    model.connectToRadio(demoInfo());

    check(model.family() == QLatin1String("sim"), "demo target selects family sim");
    check(dynamic_cast<SimBackend*>(model.backend()) != nullptr,
          "demo target builds a SimBackend (not a FlexBackend)");
    check(rebuiltSpy.count() == 1,
          "R1: the swap announces itself exactly once (seam + pan rewiring hang off this)");

    // The synthetic connect completes asynchronously on the owner thread.
    for (int i = 0; i < 40 && stateSpy.isEmpty(); ++i)
        spin(50);

    int connectedReports = 0;
    for (const auto& args : stateSpy)
        if (args.at(0).toBool()) ++connectedReports;
    check(connectedReports == 1,
          "R3: connecting the demo reports connected EXACTLY once");
    check(model.isConnected(), "model reports connected on the demo");

    // ---- R2: the 10 s VITA-49 health watchdog must not fire for the demo ----
    // Waiting it out is the point of the assertion: the watchdog is armed by the
    // connect itself, so anything short of the full window proves nothing. (It was
    // armed twice before R3 was fixed, and fired both times.)
    spin(10'600);
    if (!errSpy.isEmpty())
        std::fprintf(stderr, "  first error was: %s\n",
                     qPrintable(errSpy.first().at(0).toString()));
    check(errSpy.isEmpty(),
          "R2: no connection error within the UDP-health window on the demo");
    check(model.isConnected(), "still connected after the watchdog window");

    // R4: typed display ownership and geometry must resolve to the same pane.
    {
        const auto pans = model.panadapters();
        for (const PanadapterModel* p : pans)
            std::fprintf(stderr, "  pan present: %s\n", qPrintable(p->panId()));
        check(pans.size() == 1,
              "R4: the demo session holds exactly one panadapter (no neutral ghost)");
        bool neutralGhost = false;
        for (const PanadapterModel* p : pans)
            if (p->panId().startsWith(QStringLiteral("0xe1"), Qt::CaseInsensitive))
                neutralGhost = true;
        check(!neutralGhost,
              "R4: no pan lives in the neutral 0xE1000000 space on the demo");

        // Slice 0 must reference that same display ID.
        for (const SliceModel* s : model.slices())
            std::fprintf(stderr, "  slice %d panId=%s\n",
                         s->sliceId(), qPrintable(s->panId()));
        for (const SliceModel* s : model.slices())
            check(!s->panId().isEmpty() && model.panadapter(s->panId()) != nullptr,
                  "R4: the demo slice points at a panadapter that exists");
    }

    check(model.maxSlices() == 1 && model.maxPanadapters() == 4,
          "Demo has one receiver and four display slots");
    // Spectrum and waterfall must stay paired even with a different view active.
    if (model.activePanadapter() && model.backend()->createPanadapter()) {
        PanadapterModel* primary = model.panadapter(QStringLiteral("0x40000000"));
        PanadapterModel* second = model.panadapter(QStringLiteral("0x40000001"));
        check(primary && second && model.slices().size() == 1, "two Demo views share one slice");
        if (primary && second) {
            model.setActivePanId(primary->panId());
            primary->setDisplayRates(0, 1);
            second->setDisplayRates(0, 100);
            QSignalSpy fft(&model, &RadioModel::panFeedSpectrumReady);
            QSignalSpy rows(&model, &RadioModel::panFeedWaterfallRowReady);
            const float sample = -112.0f;
            const QByteArray bins(reinterpret_cast<const char*>(&sample), sizeof(sample));
            model.backend()->spectrumFrameReady(1, bins);
            model.backend()->spectrumFrameReady(1, bins);
            check(fft.size() == 2 && fft.first().at(0).toUInt() == second->panStreamId(),
                  "secondary spectrum uses the secondary display");
            check(rows.size() == 2 && rows.first().at(0).toUInt() == second->wfStreamId()
                      && rows.last().at(0).toUInt() == second->wfStreamId(),
                  "secondary waterfall uses its own stream and ungated rate");
            model.setActivePanId(second->panId());
            primary->setDisplayRates(0, 100);
            model.backend()->spectrumFrameReady(0, bins);
            check(!rows.isEmpty() && rows.last().at(0).toUInt() == primary->wfStreamId(),
                  "primary waterfall stays with its display after focus changes");
            check(model.backend()->createPanadapter() && model.backend()->createPanadapter()
                      && model.panadapters().size() == 4, "Demo publishes all four views");
            model.backend()->setPanCenter(second->panId(), 7'150'000.0,
                                          IRadioBackend::PanCenterIntent::Drag);
            for (const auto* view : model.panadapters()) {
                check(view->centerMhz() == 7.15, "every view reports the shared Demo center");
            }
            for (int i = 0; i < 4; ++i) {
                auto* view = model.panadapter(QStringLiteral("0x4000000%1").arg(i));
                check(view != nullptr, "published view has its expected ID");
                if (!view) { continue; }
                const float value = -90.0f - static_cast<float>(i);
                const QByteArray payload(reinterpret_cast<const char*>(&value), sizeof(value));
                view->setDisplayRates(0, 100);
                fft.clear();
                rows.clear();
                model.backend()->spectrumFrameReady(i, payload);
                check(fft.size() == 1 && fft.first().at(0).toUInt() == view->panStreamId()
                          && rows.size() == 1 && rows.first().at(0).toUInt() == view->wfStreamId()
                          && rows.first().at(1).value<QVector<float>>() == QVector<float>{value},
                      "each Demo source delivers its own bins to its paired streams");
            }
            const QString retired = second->panId();
            check(model.backend()->removePanadapter(retired), "retire the second view");
            rows.clear();
            fft.clear();
            model.backend()->spectrumFrameReady(1, bins);
            check(fft.isEmpty() && rows.isEmpty(), "a retired frame cannot fall back to the active view");
            model.backend()->setPanCenter(retired, 7'200'000.0, IRadioBackend::PanCenterIntent::Drag);
            check(primary->centerMhz() == 7.15, "a retired view cannot move the shared scene");
            check(model.backend()->createPanadapter() && model.panadapter(retired)
                      && model.panadapter(retired) != second && model.panadapter(retired)->centerMhz() == 7.15,
                  "reused slot starts at the current scene center");
            if (auto* replacement = model.panadapter(retired)) {
                replacement->setDisplayRates(0, 1);
            }
            rows.clear();
            model.backend()->spectrumFrameReady(1, bins);
            check(rows.size() == 1 && model.panadapter(retired)
                      && rows.first().at(0).toUInt() == model.panadapter(retired)->wfStreamId(),
                  "replacement view has fresh waterfall timing");
        }
    } else {
        check(false, "Demo accepts an extra view");
    }

    // ---- sim -> flex round trip ----
    check(model.slice(0) != nullptr, "Demo has one live slice before the switch");
    check(model.dataLiveness().spectrumMs >= 0, "Demo spectrum reached the model");
    check(model.rebuildBackendForTest(QStringLiteral("flex")), "switch to Flex without a dial");
    check(model.dataLiveness().spectrumMs < 0, "Flex cannot inherit the last Demo spectrum timestamp");
    check(model.family() == QLatin1String("flex"), "round-trip: back to family flex");
    check(dynamic_cast<SimBackend*>(model.backend()) == nullptr,
          "round-trip: the simulator is gone");
    check(rebuiltSpy.count() == 2, "R1: the swap back announces itself too");
    check(model.slices().isEmpty(),
          "no slice models carried across the family switches");

    if (g_failures == 0)
        std::fprintf(stderr, "demo_backend_swap_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
