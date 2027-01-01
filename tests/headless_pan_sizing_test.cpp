#include "PanControlTestFixture.h"
#include "TestSettingsProfile.h"
#include "models/HeadlessPanSizing.h"

#include <QCoreApplication>
#include <cstdio>

namespace AetherSDR {
class HeadlessPanSizingTestAccess {
public:
    static inline qint64 now = 1'000'000'000;
    static void advance(HeadlessPanSizing& sizing, int ms, quint32 stream = 0x40000001)
    {
        now += ms * 1'000'000LL;
        const auto e = sizing.m_pans.value(stream);
        if (e && e->due && now >= e->due) { sizing.wake(stream); }
    }
    static void remote(RadioModel& radio, int kind)
    {
        radio.m_lastInfo.isRouted = kind == 1;
        radio.m_sessionOverTailscale = kind == 2;
        radio.m_pathOverTailnet = kind == 3;
        radio.m_displayInventoryUncertain = kind == 4;
    }
    static HeadlessPanSizing& enable(RadioModel& radio)
    {
        radio.enableHeadlessPanSizing();
        radio.m_headlessSizing->m_now = [] { return now; };
        return *radio.m_headlessSizing;
    }
    static bool eligible(HeadlessPanSizing& sizing, quint32 id)
    {
        const auto e = sizing.m_pans.value(id);
        return e && sizing.eligible(*e);
    }
};
}

using namespace AetherSDR;
namespace {
using Access = HeadlessPanSizingTestAccess;
constexpr quint32 kPan = 0x40000001;
const QString kId = QStringLiteral("0x40000001");
const QString kObject = QStringLiteral("display pan 0x40000001");
int failures = 0;

void check(bool ok, const char* message)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", message);
    failures += !ok;
}

void startup()
{
    for (bool enabled : {false, true}) {
        PanControlFixture f;
        f.backend->onRadioSessionEstablished();
        HeadlessPanSizing* sizing = enabled ? &Access::enable(f.radio) : nullptr;
        int hints = 0;
        QObject::connect(&f.radio, &RadioModel::panDimensionsNeeded, &f.radio,
                         [&](const QString&) { ++hints; });
        f.status(kObject, {{"client_handle", "0x71"}, {"center", "14.1"}, {"bandwidth", "0.2"},
                           {"x_pixels", "50"}, {"y_pixels", "20"}});
        check(hints && f.backend->commands().filter("xpixels").isEmpty(),
              "a startup hint alone sends no dimensions");
        if (!sizing) { continue; }
        const auto initial = sizing->snapshot(kPan);
        check(initial && initial->x == 50 && initial->y == 20 && !Access::eligible(*sizing, kPan),
              "early reports survive publication without authorizing a write");
        TxOperationIntegrationTestAccess::acceptGuiRegistration(f.radio);
        sizing->registered();
        check(Access::eligible(*sizing, kPan), "local registration admits a published owned stream");
        f.remove(kId);
        check(!sizing->snapshot(kPan), "removal retires the observation");
    }
}
struct Fixture : PanControlFixture {
    HeadlessPanSizing& sizing = Access::enable(radio);

    explicit Fixture(bool begin = true)
    {
        if (begin) { backend->onRadioSessionEstablished(); }
        TxOperationIntegrationTestAccess::acceptGuiRegistration(radio);
        sizing.registered();
    }
    void dimensions(int x = 50, int y = 20)
    {
        status(kObject, {{"client_handle", "0x71"}, {"center", "14.1"}, {"bandwidth", "0.2"},
                         {"x_pixels", QString::number(x)}, {"y_pixels", QString::number(y)}});
    }
    void tick(int ms) { Access::advance(sizing, ms); }
    QStringList pixels() const { return backend->commands().filter("xpixels"); }
};

void decisions()
{
    Fixture f;
    f.dimensions();
    f.clear();
    f.tick(249);
    for (int i = 0; i < 100; ++i) { f.dimensions(); }
    check(f.pixels().isEmpty(), "settling does not dispatch early");
    f.tick(1);
    check(f.backend->commands() == QStringList{"display pan set 0x40000001 xpixels=1024 ypixels=700"},
          "one fixed pixel pair with no levels, rate or tuning changes");
    f.dimensions();
    f.tick(3000);
    f.dimensions();
    f.tick(10000);
    check(f.pixels().size() == 1 && f.sizing.snapshot(kPan)->timedOut, "timeout spends the attempt");

    for (int kind : {1, 2, 3, 4, 5, 6, 7}) {
        Fixture blocked;
        blocked.dimensions();
        Access::remote(blocked.radio, kind);
        if (kind == 5) { blocked.status(kObject, {{"client_handle", "0x72"}}); }
        if (kind == 6) { TxOperationIntegrationTestAccess::newSession(blocked.radio); }
        if (kind == 7) { blocked.backend->connected = false; }
        blocked.tick(300);
        check(blocked.pixels().isEmpty(), "recheck route, ownership, inventory and session at expiry");
    }
    Fixture absent(false);
    absent.dimensions();
    absent.tick(300);
    check(absent.pixels().isEmpty(), "no write without stream registration");

    for (const auto& [x, y] : {std::pair{1600, 20}, {50, 900}, {1024, 0}, {0, 0}, {800, 600}}) {
        Fixture saved;
        saved.dimensions(x, y);
        saved.tick(4000);
        check(saved.pixels().isEmpty(), "preserve working axes and unknown dimensions");
    }
    Fixture rival;
    rival.dimensions();
    rival.radio.requestPanDimensions(rival.radio.panadapter(kId), 900, 650, 900);
    rival.tick(300);
    check(rival.pixels().size() == 1 && rival.pixels().first().contains("xpixels=900"),
          "a newer intent cancels the queued automatic request");

    Fixture held;
    held.dimensions();
    TxOperationIntegrationTestAccess::hold(held.radio);
    emit held.radio.profileLoadStarted("global", "fixture");
    held.dimensions();
    held.tick(61000);
    check(held.pixels().isEmpty(), "extended profile hold blocks sizing despite the backend exemption");
    TxOperationIntegrationTestAccess::flush(held.radio);
    held.tick(61000);
    held.tick(250);
    check(held.pixels().size() == 1, "hold ends without needing a reply or another report");

    Fixture removed;
    removed.dimensions();
    removed.backend->onWrite = [&](const QString&) { removed.remove(kId); };
    removed.tick(300);
    check(!removed.sizing.snapshot(kPan), "synchronous deletion cannot resurrect a confirmation");
    removed.clear();
    removed.dimensions();
    removed.tick(250);
    check(removed.pixels().size() == 1, "reused ID is a new lifetime");

    Fixture refused;
    refused.dimensions();
    refused.backend->admit = false;
    refused.tick(250);
    refused.backend->admit = true;
    refused.dimensions();
    refused.tick(8000);
    check(refused.pixels().isEmpty() && refused.sizing.snapshot(kPan)->refused, "local refusal is terminal");
}
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("headless-pan-sizing"));
    if (!profile.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    startup();
    decisions();
    return failures ? 1 : 0;
}
