// rigctl `f` / `get_freq` rounding. Step tuning accumulates binary fractions,
// so a dial showing 21.154.000 can sit at 21.153999999999996 MHz. Truncating
// that to Hz told CAT clients 21153999 while `i` (get_split_freq), which
// rounds, told them 21154000 for the same slice.
//
// Socket-free: an injected stub backend and a slice fixture, driven by command
// text. Nothing is bound, opened or keyed.

#include "TestSettingsProfile.h"
#include "core/RigctlProtocol.h"
#include "core/backends/IRadioBackend.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QString>

#include <cstdio>
#include <cstdlib>
#include <memory>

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

// Supplies a connection state and nothing else: RigctlProtocol refuses to
// resolve a slice on a disconnected model.
class StubBackend final : public IRadioBackend {
public:
    bool connected{false};
    RadioCapabilities capabilities() const override { return {}; }
    bool isConnected() const override { return connected; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override { connected = false; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAudioGain(int, int) override {}
    void setSliceAudioMute(int, bool) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setPanBandwidth(const QString&, double) override {}
    void setKeying(bool, const TxCoordinator::Operation&,
                   const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

void testSteppedFrequencyIsRounded()
{
    RadioModel radio;
    auto owned = std::make_unique<StubBackend>();
    StubBackend* backend = owned.get();
    radio.setBackendForTest(std::move(owned), QStringLiteral("get-freq-round-test"));
    // Fixtures are refused while connected, so the link comes up afterwards.
    if (!radio.automationApplySliceFixture(0, QStringLiteral("A")) || !radio.slice(0)) {
        std::fprintf(stderr, "FATAL: could not install the slice fixture\n");
        std::exit(2);
    }
    backend->connected = true;

    SliceModel* slice = radio.slice(0);
    slice->setFrequency(21.152);
    for (int i = 0; i < 20; ++i) {
        slice->setFrequency(slice->frequency() + 100 / 1e6);
    }
    // The premise: the sum landed just below 21.154 MHz. Without it a
    // truncating reply would pass too.
    check(slice->frequency() < 21.154 && slice->frequency() > 21.1539999,
          "20 steps of 100 Hz land a hair below 21.154 MHz",
          QString::number(slice->frequency(), 'g', 17));

    RigctlProtocol rig(&radio);
    rig.setSliceIndex(0);

    QString reply = rig.handleLine(QStringLiteral("f"));
    check(reply == QStringLiteral("21154000\n"), "bare 'f' answers the nearest Hz", reply);

    // '+' stays on for the rest of the session, so it gets its own.
    RigctlProtocol extendedRig(&radio);
    extendedRig.setSliceIndex(0);
    reply = extendedRig.handleLine(QStringLiteral("+f"));
    check(reply == QStringLiteral("get_freq:\nFrequency: 21154000\nRPRT 0\n"),
          "extended '+f' answers the nearest Hz", reply);

    slice->setFrequency(14.074123);
    reply = rig.handleLine(QStringLiteral("f"));
    check(reply == QStringLiteral("14074123\n"), "an odd Hz value is unchanged", reply);
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("rigctl-get-freq-round-test"));
    QCoreApplication app(argc, argv);
    if (!profile.isValid()) {
        return 1;
    }
    testSteppedFrequencyIsRounded();
    std::printf("%s\n", g_failed == 0 ? "ALL PASSED" : "FAILURES");
    return g_failed == 0 ? 0 : 1;
}
