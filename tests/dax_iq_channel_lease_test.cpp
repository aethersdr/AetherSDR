// DaxIqChannelLease: a lease that loses its stream to another owner must stop
// forwarding IQ and stop binding, without touching the successor.
#include "PanControlTestFixture.h"
#include "IqStatusFixture.h"
#include "models/DaxIqChannelLease.h"
#include "models/RadioModel.h"
#include "models/DaxIqModel.h"

#include <QCoreApplication>
#include <QSignalSpy>
#include <cstdio>

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool passed, const char* message)
{
    std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", message);
    failures += !passed;
}
struct LeaseFixture : PanControlFixture {
    LeaseFixture()
    {
        backend->setAudioCommandSinkForTest([this](const QString& command, FlexBackend::CommandReply reply,
                                                   const AudioControlGuard& guard) {
            if (!backend->admit || !guard.permits()) { return false; }
            backend->writes.push_back({command, [reply](const RadioControlReply& result) {
                if (reply) { reply(result.code, result.message); }
            }});
            return true;
        });
    }
    // Radio confirms the IQ stream for channel 1 (reply to the create, then status).
    void confirm(size_t writeIndex, quint32 id, const char* pan = "0x40000001")
    {
        backend->answer(writeIndex, {RadioControlReply::Kind::Accepted, 0, QStringLiteral("0x%1").arg(id, 0, 16)});
        radio.daxIqModel().applyStreamDelta(iqStatus(id, {{"daxiq_channel", "1"}, {"daxiq_rate", "48000"}, {"pan", pan}}));
    }
};
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    // No real pactl module or pipe from a test run.
    DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });
    LeaseFixture f;
    DaxIqModel& iq = f.radio.daxIqModel();

    int binds = 0, blocks = 0;
    DaxIqChannelLease lease(f.radio, 1);
    QObject::connect(&lease, &DaxIqChannelLease::iqSamples, [&] { ++blocks; });
    QSignalSpy lost(&lease, &DaxIqChannelLease::lost);
    const auto binder = [&](const QString&, int) { ++binds; return true; };

    check(lease.acquire(QStringLiteral("0x40000001"), binder) && lease.isHeld(), "lease acquires a free channel");
    f.confirm(f.backend->writes.size() - 1, 0x100);
    check(binds == 1, "pan bound once the stream is confirmed");
    emit iq.iqSamplesReady(1, QVector<float>{0.f, 0.f}, 48000);
    check(blocks == 1, "own stream's IQ is forwarded");

    // Ownership loss: the stream is removed, then another owner recreates the
    // channel (a different pan, a different stream id).
    iq.handleStreamRemoved(0x100);
    check(!lease.isHeld() && lost.count() == 1, "removal drops the lease and emits lost() once");
    check(iq.createStream(1), "another owner recreates the channel");
    f.confirm(f.backend->writes.size() - 1, 0x200);
    const size_t writes = f.backend->writes.size();
    emit iq.iqSamplesReady(1, QVector<float>{0.f, 0.f}, 48000);
    check(blocks == 1, "the successor's IQ is not forwarded to the old lease");
    lease.rebindPan(QStringLiteral("0x40000002"), binder);
    check(binds == 1, "the old lease does not rebind the successor's channel");
    lease.release();
    check(iq.stream(1).exists && iq.stream(1).streamId == 0x200 && f.backend->writes.size() == writes,
          "releasing the lost lease leaves the successor's stream alone");
    check(lost.count() == 1, "lost() is emitted once");

    std::printf("%s\n", failures ? "FAILED" : "ALL PASSED");
    return failures ? 1 : 0;
}
