#include "PanControlTestFixture.h"
#include "TestSettingsProfile.h"
#include "models/HeadlessPanSizing.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QMap>
#include <QMetaObject>
#include <cstdio>
#include <memory>
#include <utility>

namespace AetherSDR {
class HeadlessPanSizingTestAccess {
public:
    static inline qint64 now = 1'000'000'000;
    static void advance(HeadlessPanSizing& sizing, int ms, quint32 stream = 0x40000001)
    {
        now += ms * 1'000'000LL;
        const auto e = sizing.m_pans.value(stream);
        if (e && e->due && now >= e->due && e->timer.isActive() && e->timer.remainingTime() >= 0) {
            QMetaObject::invokeMethod(&e->timer, "timeout", Qt::DirectConnection);
        }
    }
    static bool armed(const HeadlessPanSizing& sizing, int interval)
    {
        const auto e = sizing.m_pans.value(0x40000001);
        return e && e->timer.isActive() && e->timer.interval() == interval
            && e->timer.remainingTime() >= 0 && e->timer.remainingTime() <= interval;
    }
    static void extendHold(RadioModel& radio)
    {
        radio.m_profileLoadRadioStateWriteHoldUntilMs = QDateTime::currentMSecsSinceEpoch() + 120000;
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
    static void obsoleteOwner(HeadlessPanSizing& sizing, quint32 id)
    {
        ++sizing.m_pans.value(id)->owner;
    }
    static void injectedWaterfall(RadioModel& radio)
    {
        DisplayObservation wf;
        wf.kind = DisplayObservation::Kind::Waterfall;
        wf.id = QStringLiteral("0x42000001");
        wf.statusEpoch = radio.m_observationEpoch;
        wf.values.xPixels = 50;
        wf.values.yPixels = 20;
        radio.applyDisplayValues(radio.panadapter(QStringLiteral("0x40000001")), wf, false);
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
    std::shared_ptr<ReceiveDataEpoch> epoch = std::make_shared<ReceiveDataEpoch>();
    void frame(int width = 1024, quint64 generation = 1, qint64 timestamp = -1, float floorDbm = -135)
    {
        Access::now += 40'000'000;
        ReceiveSpectrumFrame frame;
        frame.streamId = kPan;
        frame.binsDbm.fill(-98, width);
        frame.receipt.monotonicNs = timestamp < 0 ? Access::now : timestamp;
        frame.decodeScale = {floorDbm, -40, generation};
        frame.lease = epoch;
        emit backend->receiveSpectrumReady(frame);
    }
    void row(quint32 stream, quint32 timecode)
    {
        Access::now += 70'000'000;
        ReceiveWaterfallRow row;
        row.streamId = stream;
        row.intensity = {2, 3, 1, 7};
        row.lowMhz = 13.98;
        row.highMhz = 14.22;
        row.timecode = timecode;
        row.receipt.monotonicNs = Access::now;
        row.lease = epoch;
        emit backend->receiveWaterfallReady(row);
    }
    void tick(int ms) { Access::advance(sizing, ms); }
    QStringList pixels() const { return backend->commands().filter("xpixels"); }
};

void decisions()
{
    Fixture f;
    f.dimensions();
    f.clear();
    check(Access::armed(f.sizing, 250), "a real single-shot timer backs the settle deadline");
    f.tick(249);
    for (int i = 0; i < 100; ++i) { f.dimensions(); }
    check(f.pixels().isEmpty(), "settling does not dispatch early");
    f.tick(1);
    check(f.backend->commands() == QStringList{"display pan set 0x40000001 xpixels=1024 ypixels=700"},
          "one fixed pixel pair with no levels, rate or tuning changes");
    f.tick(249);
    check(f.backend->commands().size() == 1, "allow a spontaneous status echo first");
    f.tick(1);
    f.tick(250);
    check(f.backend->commands().size() == 2 && f.backend->commands().last() == "sub pan all",
          "one status replay without another size request when the radio does not echo");
    f.dimensions();
    f.tick(2500);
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

    for (const auto& [x, y] : {std::pair{1600, 20}, {800, 20}, {50, 900}, {50, 500}}) {
        Fixture partial;
        partial.dimensions(x, y);
        partial.tick(250);
        const int width = x == 50 ? 1024 : x;
        const int height = y == 20 ? 700 : y;
        check(partial.pixels() == QStringList{QStringLiteral("display pan set 0x40000001 xpixels=%1 ypixels=%2")
                  .arg(width).arg(height)}, "only replace the startup axis");
        partial.status(kObject, x == 50 ? QMap<QString, QString>{{"x_pixels", "1024"}}
                                       : QMap<QString, QString>{{"y_pixels", "700"}});
        for (int i = 0; i < 3; ++i) { partial.frame(width); }
        check(partial.sizing.snapshot(kPan)->decision == "confirmed",
              "the retained axis and a fresh echo of the corrected axis confirm the requested pair");
    }
    for (const auto& [x, y] : {std::pair{1024, 0}, {0, 0}, {800, 600}}) {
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
    Access::extendHold(held.radio);
    emit held.radio.profileLoadStarted("global", "fixture");
    held.dimensions();
    check(Access::armed(held.sizing, 60000), "a longer profile hold caps the timer at sixty seconds");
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

void topology()
{
    Fixture f;
    const QString other = QStringLiteral("0x40000002");
    f.publish(other);
    f.status("display pan " + other, {{"x_pixels", "50"}});
    f.dimensions();
    f.clear();
    f.tick(250);
    Access::advance(f.sizing, 0, kPan + 1);
    check(f.pixels().size() == 2 && f.pixels()[0].contains(kId) && f.pixels()[1].contains(other),
          "independent deadlines for pans in reverse publication order");
    f.tick(250);
    Access::advance(f.sizing, 0, kPan + 1);
    check(f.backend->commands().count("sub pan all") == 1, "one replay covers both pending pans");
    f.status(kObject, {{"client_handle", "0x72"}});
    f.dimensions();
    f.tick(250);
    check(f.sizing.snapshot(kPan)->requests == 1 && f.sizing.snapshot(kPan + 1)->requests == 1
          && f.pixels().size() == 3, "owner handoff retires only that lifetime");

    Fixture stale;
    stale.dimensions();
    Access::obsoleteOwner(stale.sizing, kPan);
    stale.tick(300);
    check(stale.pixels().isEmpty() && !stale.sizing.snapshot(kPan),
          "stream ID and handle alone cannot admit an old ownership revision");

    Fixture restore;
    restore.dimensions();
    restore.tick(200);
    restore.dimensions(1200, 750);
    restore.tick(5000);
    check(restore.pixels().isEmpty(), "restoration during settling wins");
    Fixture sync;
    sync.dimensions();
    sync.backend->onWrite = [&](const QString&) { sync.dimensions(1024, 700); };
    sync.tick(250);
    sync.frame();
    sync.frame();
    sync.frame();
    sync.tick(300);
    check(sync.sizing.snapshot(kPan)->qualifiedNs && sync.pixels().size() == 1
          && !sync.backend->commands().contains("sub pan all"),
          "synchronous reports are retained across dispatch");
    Fixture replay;
    replay.dimensions();
    replay.tick(250);
    replay.backend->onWrite = [&](const QString& command) {
        if (command == "sub pan all") { replay.dimensions(1024, 700); }
    };
    replay.tick(250);
    replay.frame();
    replay.frame();
    replay.frame();
    check(replay.sizing.snapshot(kPan)->decision == "confirmed" && replay.pixels().size() == 1,
          "a status replay can confirm both axes without resending the pixel pair");
    Fixture diverted;
    diverted.dimensions();
    diverted.tick(250);
    diverted.status(kObject, {{"client_handle", "0x72"}});
    diverted.tick(500);
    check(!diverted.backend->commands().contains("sub pan all"), "no replay after ownership loss");

    Fixture nested;
    nested.dimensions();
    nested.backend->onWrite = [&](const QString&) {
        nested.backend->onWrite = {};
        nested.radio.requestPanDimensions(nested.radio.panadapter(kId), 800, 500, 800);
    };
    nested.tick(250);
    check(nested.sizing.snapshot(kPan)->decision == "superseded", "nested caller wins inside send");

    Fixture interrupted;
    interrupted.dimensions();
    interrupted.tick(250);
    TxOperationIntegrationTestAccess::hold(interrupted.radio);
    emit interrupted.radio.profileLoadStarted("global", "fixture");
    TxOperationIntegrationTestAccess::flush(interrupted.radio);
    interrupted.dimensions();
    interrupted.tick(10000);
    check(interrupted.pixels().size() == 1 && !interrupted.sizing.snapshot(kPan)->timedOut,
          "profile cancels confirmation without refunding a spent attempt");

    Fixture invalid;
    invalid.publish(kId);
    invalid.status(kObject, {{"x_pixels", "garbage"}, {"y_pixels", "100000"}});
    invalid.tick(5000);
    check(!invalid.sizing.snapshot(kPan)->y && invalid.pixels().isEmpty(), "ignore malformed and out-of-domain axes");
}

void qualification()
{
    Fixture f;
    f.dimensions();
    f.tick(250);
    const auto ready = [&] { return f.sizing.snapshot(kPan).value().qualifiedNs != 0; };
    const qint64 old = Access::now;
    f.tick(20);
    f.dimensions(1024, 700);
    f.frame(1024, 1, old);
    f.frame();
    f.dimensions(1024, 700);
    f.frame();
    check(!ready(), "queued pre-sync spectrum cannot qualify");
    const qint64 queued = Access::now + 1;
    f.tick(10);
    f.status(kObject, {{"min_dbm", "-145"}});
    f.frame(1024, 1, queued);
    check(!ready(), "a queued old-range frame cannot finish confirmation after a range-only status");
    f.frame(1024, 2, -1, -145);
    f.frame(1024, 2, -1, -145);
    check(!ready(), "the new range needs three fresh frames");
    f.status(kObject, {{"min_dbm", "-145"}});
    f.frame(1024, 2, -1, -145);
    check(ready() && f.sizing.snapshot(kPan)->decision == "confirmed",
          "three current matching spectra qualify without a waterfall");
    f.status(kObject, {{"min_dbm", "-135"}});
    check(!ready(), "a range change invalidates previously qualified samples");
    f.dimensions(1024, 500);
    f.dimensions(1024, 700);
    f.frame();
    f.frame();
    check(!ready(), "height A to B to A restarts qualification at fixed width");
    f.frame(1024, 2);
    check(!ready(), "range generation restarts qualification");
    f.frame(1024, 2);
    f.frame(1024, 2);
    check(ready(), "matching range qualifies again");
    f.dimensions();
    check(!ready() && !f.sizing.snapshot(kPan)->calibrated, "startup report invalidates retained height");
    f.tick(250);
    check(f.pixels().size() == 1, "a confirmed reset respects the minimum spacing");
    f.tick(5000);
    check(f.pixels().size() == 2, "one deferred recovery when the reset persists");

    Fixture missing;
    missing.dimensions(1024, 0);
    for (int i = 0; i < 5; ++i) { missing.frame(); }
    check(!missing.sizing.snapshot(kPan)->qualifiedNs, "fallback height cannot confirm calibration");
    missing.status(kObject, {{"y_pixels", "700"}});
    missing.frame(1024, 0);
    missing.frame(1024, 1, 0);
    missing.frame(1024, 1, Access::now + 1'000'000'000);
    missing.frame();
    missing.frame();
    check(!missing.sizing.snapshot(kPan)->qualifiedNs, "absent scale, missing and future timestamps excluded");
    missing.epoch->active = false;
    missing.frame();
    check(!missing.sizing.snapshot(kPan)->qualifiedNs, "revoked lease cannot complete readiness");

    Fixture inferred;
    inferred.publish(kId);
    inferred.frame(50);
    inferred.frame(50);
    inferred.tick(300);
    check(inferred.pixels().isEmpty(), "two tiny frames are insufficient");
    inferred.frame(50);
    inferred.tick(250);
    check(inferred.pixels().size() == 1, "three tiny frames without dimension evidence admit sizing");

    Fixture late;
    late.dimensions();
    late.tick(250);
    late.tick(3001);
    late.dimensions(900, 500);
    for (int i = 0; i < 3; ++i) { late.frame(900); }
    check(late.sizing.snapshot(kPan)->timedOut && late.sizing.snapshot(kPan)->qualifiedNs
          && late.pixels().size() == 1, "late qualification preserves the timeout and radio-selected size");
}

void rows()
{
    Fixture f;
    f.dimensions(900, 500);
    for (int i = 0; i < 3; ++i) { f.frame(900); }
    const auto state = [&] { return f.sizing.snapshot(kPan).value(); };
    constexpr quint32 child = 0x42000001;
    f.row(child, 3);
    check(!state().samples && state().qualifiedNs, "unpaired rows are ignored");
    f.status(kObject, {{"waterfall", "0x42000001"}});
    f.status("display waterfall 0x42000001", {{"client_handle", "0x71"}, {"panadapter", kId},
                                               {"x_pixels", "50"}, {"y_pixels", "20"}});
    Access::injectedWaterfall(f.radio);
    f.row(child, 0xffffffff);
    f.row(child, 0);
    f.tick(350);
    check(state().samples == 4 && state().advancing && state().lowMhz == 13.98
          && state().highMhz == 14.22 && state().qualifiedNs && f.pixels().isEmpty(),
          "child size is never pan evidence and timecode wrap preserves progress");
    f.status(kObject, {{"waterfall", "0x42000002"}});
    check(!state().samples && !state().advancing && state().qualifiedNs, "child replacement resets only rows");
    QObject::connect(&f.radio, &RadioModel::panFeedWaterfallAutoBlackLevel, &f.radio,
                     [&](quint32, quint32) { f.remove(kId); });
    f.row(child + 1, 4);
    check(!f.sizing.snapshot(kPan), "auto-black callback may retire the pan before row delivery");
}
}

int main(int argc, char** argv)
{
    qunsetenv("AETHERD_DISPLAY_DIAGNOSTICS");
    TestSettingsProfile profile(QStringLiteral("headless-pan-sizing"));
    if (!profile.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    startup();
    decisions();
    topology();
    qualification();
    rows();
    return failures ? 1 : 0;
}
