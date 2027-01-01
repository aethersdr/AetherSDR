#include "FlexStatusTestSupport.h"
#include "TestSettingsProfile.h"
#include "SeamThreadAffinityProbe.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexReceiveData.h"
#include "core/backends/flex/PanadapterStream.h"
#include "models/RadioModel.h"
#include "core/backends/flex/FlexStatusIngress.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonObject>
#include <QSemaphore>
#include <QSignalSpy>
#include <QThread>
#include <QtEndian>
#include <cmath>
#include <iostream>
#include <memory>
#include <variant>

using namespace AetherSDR;
namespace AetherSDR {
class FlexReceiveDataTestAccess {
public:
    static void begin(FlexBackend& backend) { backend.m_receiveData->begin(); }
    static void suppressFirmwareLookup(FlexBackend& backend) { backend.m_firmwareLookupInFlight = true; }
    static void rebind(FlexBackend& backend) { backend.m_receiveData->rebind(); }
    // A disconnect that lands after a new connect has begun.
    static void lateDisconnect(RadioModel& radio)
    {
        radio.m_connectedStatusEpoch = FlexStatusTestPeer::beginSession(radio);
        FlexStatusTestPeer::beginSession(radio);
        radio.onDisconnected();
    }
    static void endingDisconnect(RadioModel& radio)
    {
        radio.m_connectedStatusEpoch = FlexStatusTestPeer::beginSession(radio);
        radio.onDisconnected();
    }
    static void fft(PanadapterStream& stream, quint32 id, quint32 sequence)
    {
        QByteArray packet(48, '\0');
        auto* raw = reinterpret_cast<uchar*>(packet.data());
        qToBigEndian<quint16>(4, raw + 30);
        qToBigEndian<quint16>(2, raw + 32);
        qToBigEndian<quint16>(4, raw + 34);
        qToBigEndian<quint32>(sequence, raw + 36);
        for (int i = 0; i < 4; ++i) { qToBigEndian<quint16>(350, raw + 40 + 2 * i); }
        stream.decodeFFT(raw, packet.size(), false, id);
    }
    static void waterfall(PanadapterStream& stream, quint32 id, quint32 sequence)
    {
        QByteArray packet(72, '\0');
        auto* raw = reinterpret_cast<uchar*>(packet.data());
        qToBigEndian<qint64>(-524288000LL, raw + 28); // -500 Hz near-DC overhang
        qToBigEndian<qint64>(393216000LL, raw + 36); // 375 Hz/bin, FlexLib VitaFrequency
        qToBigEndian<quint32>(50, raw + 44);
        qToBigEndian<quint16>(4, raw + 48);
        qToBigEndian<quint16>(1, raw + 50);
        qToBigEndian<quint32>(sequence, raw + 52);
        qToBigEndian<quint32>(12345, raw + 56);
        qToBigEndian<quint16>(4, raw + 60);
        for (int i = 0; i < 4; ++i) { qToBigEndian<qint16>(12800 + i * 128, raw + 64 + 2 * i); }
        stream.decodeWaterfallTile(raw, packet.size(), false, id);
    }
    // A whole FFT frame as it comes from the radio, every point at `row`.
    static void fftPacket(PanadapterStream& stream, quint32 id, quint32 frame, quint16 row)
    {
        QByteArray packet(48, '\0');
        auto* raw = reinterpret_cast<uchar*>(packet.data());
        qToBigEndian<quint32>(0x3850000c, raw);
        qToBigEndian<quint32>(id, raw + 4);
        qToBigEndian<quint32>(PanadapterStream::PCC_FFT, raw + 12);
        qToBigEndian<quint16>(4, raw + 30);
        qToBigEndian<quint16>(2, raw + 32);
        qToBigEndian<quint16>(4, raw + 34);
        qToBigEndian<quint32>(frame, raw + 36);
        for (int i = 0; i < 4; ++i) { qToBigEndian<quint16>(row, raw + 40 + 2 * i); }
        stream.processDatagram(packet);
    }
    static void displayPacket(PanadapterStream& stream, quint32 id)
    {
        QByteArray packet(48, '\0');
        auto* raw = reinterpret_cast<uchar*>(packet.data());
        qToBigEndian<quint32>(0x3850000c, raw);
        qToBigEndian<quint32>(id, raw + 4);
        qToBigEndian<quint32>(PanadapterStream::PCC_FFT, raw + 12);
        stream.processDatagram(packet);
    }
    static void meters(PanadapterStream& stream)
    {
        QByteArray packet(36, '\0');
        auto* raw = reinterpret_cast<uchar*>(packet.data());
        qToBigEndian<quint16>(5, raw + 28);
        qToBigEndian<qint16>(-12800, raw + 30);
        qToBigEndian<quint16>(6, raw + 32);
        qToBigEndian<qint16>(3200, raw + 34);
        stream.decodeMeterData(raw, packet.size(), false);
    }
    static void telemetry(FlexBackend& backend)
    {
        ReceiveTelemetry snapshot;
        snapshot.lease = backend.m_receiveData->sessionLease();
        snapshot.receipt = ReceiveReceipt::now();
        snapshot.rxBytes = 4096;
        snapshot.packets = 50;
        snapshot.errors = 2;
        snapshot.firstPacketSeen = true;
        snapshot.localEndpoint = "192.0.2.1:50000";
        snapshot.categories[ReceiveStreamStats::Spectrum] = {2048, 20, 1};
        backend.m_receiveData->telemetry(snapshot);
    }
    static void ingest(PanadapterStream& stream, int sequence, qint64 nowMs)
    {
        QByteArray packet(28 + 240 * 2, '\0');
        auto* raw = reinterpret_cast<uchar*>(packet.data());
        qToBigEndian<quint32>(0x38500000u | (quint32(sequence & 15) << 16), raw);
        qToBigEndian<quint32>(0x04000008, raw + 4);
        qToBigEndian<quint32>(0x0123, raw + 12);
        stream.m_rxReorderNowForTest = nowMs;
        stream.processDatagram(packet);
    }
    static void expire(PanadapterStream& stream, qint64 nowMs)
    {
        stream.m_rxReorderNowForTest = nowMs;
        stream.flushRxReorder();
    }
    static void resetScore(RadioModel& radio) { radio.resetNetworkHealthSamples(); }
    static int scoreGaps(RadioModel& radio)
    {
        radio.evaluateNetworkQuality();
        return radio.m_packetLossWindowErrors;
    }
    static void publishTelemetry(PanadapterStream& stream)
    {
        stream.publishReceiveTelemetry();
    }
};
}
namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::cout << (condition ? "PASS: " : "FAIL: ") << message << '\n';
    if (!condition) { ++failures; }
}
void drain() { for (int i = 0; i < 4; ++i) { QCoreApplication::processEvents(QEventLoop::AllEvents); } }
void registrationLifecycle()
{
    quint64 wake = 0;
    auto delivery = std::make_shared<FlexReceiveData>([&](quint64 generation) { wake = generation; });
    PanadapterStream stream(nullptr, delivery);
    constexpr quint32 pan = 0xc0000001u;
    constexpr quint32 waterfall = 0xf2000001u;
    stream.registerPanStream(pan);
    check(stream.streamDiagnostics().registered.pans.isEmpty(), "no phantom registration before receive session");
    delivery->begin();
    stream.registerPanStream(pan);
    const auto original = delivery->streamLease(pan, false);
    stream.setYPixels(pan, 1400);
    stream.registerPanStream(pan);
    check(original && original == delivery->streamLease(pan, false), "duplicate preserves live stream");
    const auto checkHeight = [&](int height) {
        FlexReceiveDataTestAccess::fft(stream, pan, 1);
        const auto events = delivery->take(wake);
        const auto* frame = events.size() == 1 ? std::get_if<ReceiveSpectrumFrame>(&events.front()) : nullptr;
        check(frame && !frame->binsDbm.isEmpty()
              && std::abs(frame->binsDbm.front() + 40 + 350.0f * 90 / (height - 1)) < .001f,
              "FFT bins use only the current registration's calibration");
    };
    checkHeight(1400);
    stream.unregisterPanStream(pan);
    FlexReceiveDataTestAccess::displayPacket(stream, pan + 1);
    check(stream.streamDiagnostics().orphans.isEmpty(), "registration lag is not a leak");
    FlexReceiveDataTestAccess::displayPacket(stream, pan);
    const auto orphan = stream.streamDiagnostics();
    check(orphan.orphans.size() == 1 && orphan.orphans.front().streamId == pan
          && !orphan.orphans.front().waterfall && orphan.orphans.front().packets == 1,
          "retired high-bit ID still detected after the last pan closes");
    stream.resetOrphanStreams();
    check(stream.streamDiagnostics().orphans.isEmpty(), "orphan reset immediately visible");
    FlexReceiveDataTestAccess::displayPacket(stream, pan);
    check(stream.streamDiagnostics().orphans.size() == 1, "reset preserves leak detection history");
    stream.registerPanStream(pan);
    check(stream.streamDiagnostics().orphans.isEmpty(), "reclaim clears stale leak evidence");
    checkHeight(700);
    stream.setYPixels(pan, 1050);
    stream.clearRegisteredStreams();
    stream.registerPanStream(pan);
    checkHeight(700);
    FlexReceiveDataTestAccess::displayPacket(stream, pan + 1);
    check(stream.streamDiagnostics().orphans.isEmpty(), "unknown display remains unclaimed");
    for (quint32 i = 1; i <= FlexReceiveData::kMaxStreams; ++i) {
        stream.registerWfStream(i);
    }
    stream.registerWfStream(waterfall);
    check(!delivery->streamLease(waterfall, true) && !stream.streamDiagnostics().registered.waterfalls.contains(waterfall),
          "capacity refusal cannot appear active in diagnostics");
    stream.unregisterWfStream(1);
    stream.registerWfStream(waterfall);
    check(delivery->streamLease(waterfall, true) && stream.streamDiagnostics().registered.waterfalls.contains(waterfall),
          "previously refused waterfall can be admitted after retirement");
}

void anotherPictureInItsPlace()
{
    quint64 wake = 0;
    auto delivery = std::make_shared<FlexReceiveData>([&](quint64 generation) { wake = generation; });
    PanadapterStream stream(nullptr, delivery);
    constexpr quint32 pan = 0x40000000u;
    constexpr quint32 other = 0x40000001u;
    delivery->begin();
    stream.registerPanStream(pan);
    stream.setYPixels(pan, 500);
    stream.setDbmRange(pan, -140.0f, -40.0f);
    const auto level = [&](quint32 id, quint32 frame, quint16 row) -> std::optional<float> {
        FlexReceiveDataTestAccess::fftPacket(stream, id, frame, row);
        const auto events = delivery->take(wake);
        const auto* spectrum = events.size() == 1 ? std::get_if<ReceiveSpectrumFrame>(&events.front()) : nullptr;
        if (!spectrum) { return std::nullopt; }
        check(spectrum->streamId == pan, "a picture is always the shown panadapter's");
        return spectrum->binsDbm.front();
    };
    check(level(pan, 5000, 0) == -40.0f && !level(other, 7, 499), "each shows its own, the hidden one nothing");
    stream.swapDisplay({pan, 0x42000000u, other, 0x42000001u});
    const auto shown = level(other, 8, 499);
    check(shown && std::abs(*shown + 140.0f) < .01f, "the other picture, at once and on the same scale");
    check(!level(pan, 5001, 0), "its own is dropped meanwhile");
    stream.setDbmRange(pan, -120.0f, -20.0f);
    const auto rescaled = level(other, 9, 499);
    check(rescaled && std::abs(*rescaled + 120.0f) < .01f, "a new range counts for it too");
    stream.swapDisplay({});
    check(level(pan, 12, 0) == -20.0f && !level(other, 10, 499), "and back");
    stream.swapDisplay({pan, 0x42000000u, other, 0x42000001u});
    stream.unregisterPanStream(pan);
    check(!level(other, 11, 499), "no picture for a panadapter that is gone");
}
void repeatedSessionStart()
{
    FlexBackend backend;
    FlexReceiveDataTestAccess::suppressFirmwareLookup(backend);
    PanadapterStream* stream = backend.panStream();
    constexpr quint32 pan = 0xf0000001u;
    constexpr quint32 waterfallId = 0xf2000001u;
    const ReceiveDisplays displays{{pan}, {waterfallId}};
    QSignalSpy spectrum(&backend, &IRadioBackend::receiveSpectrumReady);
    QSignalSpy waterfall(&backend, &IRadioBackend::receiveWaterfallReady);
    const auto produce = [&] {
        QMetaObject::invokeMethod(stream, [&] {
            FlexReceiveDataTestAccess::fft(*stream, pan, 1);
            FlexReceiveDataTestAccess::waterfall(*stream, waterfallId, 1);
        }, Qt::BlockingQueuedConnection);
    };
    const auto unregistered = [&] {
        const ReceiveDisplays active = stream->registeredDisplays();
        return active.pans.isEmpty() && active.waterfalls.isEmpty();
    };
    backend.onRadioSessionEstablished();
    backend.syncReceiveDisplays(displays);
    produce();
    backend.onRadioSessionEstablished();
    check(unregistered(), "a repeated session start drops stale worker registrations");
    QMetaObject::invokeMethod(stream, [stream] {
        FlexReceiveDataTestAccess::displayPacket(*stream, pan);
    }, Qt::BlockingQueuedConnection);
    check(stream->streamDiagnostics().orphans.isEmpty(), "a prior session cannot arm orphan detection");
    backend.syncReceiveDisplays(displays);
    drain();
    check(spectrum.empty() && waterfall.empty(), "the previous session cannot deliver queued frames");
    produce();
    drain();
    check(spectrum.size() == 1 && waterfall.size() == 1,
          "unchanged display IDs deliver both planes after a repeated session start");
    backend.retireReceiveData();
    check(unregistered(), "retirement clears the worker even when diagnostics mask inactive sessions");
}

void nestedDelivery()
{
    RadioModel radio;
    auto* backend = dynamic_cast<FlexBackend*>(radio.backend());
    PanadapterStream* stream = backend->panStream();
    FlexReceiveDataTestAccess::begin(*backend);
    stream->registerPanStream(1); stream->registerWfStream(2);
    QSignalSpy rows(&radio, &RadioModel::panFeedWaterfallRowReady);
    const auto produce = [&](quint32 sequence) {
        QMetaObject::invokeMethod(stream, [&, sequence] {
            FlexReceiveDataTestAccess::fft(*stream, 1, sequence);
            FlexReceiveDataTestAccess::waterfall(*stream, 2, sequence);
        }, Qt::BlockingQueuedConnection);
    };
    bool nested = false;
    QObject::connect(&radio, &RadioModel::panFeedSpectrumReady, &radio, [&] {
        if (!nested) { nested = true; produce(2); drain(); }
    });
    produce(1); drain();
    check(rows.size() == 2 && rows[0][4].toUInt() == 1 && rows[1][4].toUInt() == 2,
          "nested event loop cannot deliver newer waterfall rows before the detached batch");
}

void meterClock()
{
    MeterModel model;
    MeterDef def; def.index = 5; def.source = "SLC"; def.sourceIndex = 0;
    def.name = "LEVEL"; def.unit = "dBm";
    model.defineMeter(def);
    auto session = std::make_shared<ReceiveDataEpoch>();
    auto definition = std::make_shared<ReceiveDataEpoch>(); definition->session = session;
    ReceiveMeterBatch batch{{{5, -85.5f, definition}}, ReceiveReceipt::now(), session};
    batch.receipt.monotonicNs -= 300'000'000;
    batch.receipt.utcMs -= 300;
    model.updateReceivedValues(batch);
    check(model.value(5) == -85.5f && model.valueAgeMs(5) >= 300
          && model.valueUpdatedAtMs(5) == batch.receipt.utcMs,
          "delivery keeps receipt age and public UTC timestamp");
    check(model.allMeters()[0].toObject().value("age_ms").toInt() >= 300,
          "snapshot age agrees with the scalar age");
    const qint64 originalUtc = model.valueUpdatedAtMs(5);
    ReceiveMeterBatch late = batch;
    late.receipt.monotonicNs -= 10'000'000;
    late.samples[0].value = -50;
    model.updateReceivedValues(late);
    check(model.value(5) == -85.5f && model.valueUpdatedAtMs(5) == originalUtc,
          "out-of-order delivery does not overwrite a newer observation");
    batch.receipt = ReceiveReceipt::now();
    batch.receipt.utcMs -= 24 * 60 * 60 * 1000;
    model.updateReceivedValues(batch);
    check(model.valueAgeMs(5) >= 0 && model.valueAgeMs(5) < 100,
          "freshness uses monotonic receipt time despite a wall-clock correction");
    definition->active.store(false);
    batch.samples[0].value = -40;
    model.updateReceivedValues(batch);
    check(model.value(5) == -85.5f, "retired meter definition cannot update model");
    definition = std::make_shared<ReceiveDataEpoch>(); definition->session = session;
    batch = {{{5, -80, definition}, {6, 55, definition}}, ReceiveReceipt::now(), session};
    MeterDef temp; temp.index = 6; temp.source = "RAD"; temp.name = "PATEMP"; temp.unit = "degC";
    model.defineMeter(temp);
    QObject::connect(&model, &MeterModel::meterUpdated, &model, [&](int id, float) {
        if (id == 5) { model.clear(); }
    });
    model.updateReceivedValues(batch);
    check(model.allMeters().empty() && model.valueAgeMs(6) == -1,
          "clear inside a meter callback cannot resurrect the rest of the batch");

}

void latePacketTelemetry()
{
    RadioModel radio;
    auto* backend = dynamic_cast<FlexBackend*>(radio.backend());
    check(backend != nullptr, "Flex backend available for late-packet telemetry");
    if (!backend) { return; }
    PanadapterStream* stream = backend->panStream();
    FlexReceiveDataTestAccess::begin(*backend);
    stream->registerPanStream(1);
    stream->registerWfStream(2);
    QMetaObject::invokeMethod(stream, [&] {
        FlexReceiveDataTestAccess::fft(*stream, 1, 2);
        FlexReceiveDataTestAccess::fft(*stream, 1, 1);
        FlexReceiveDataTestAccess::waterfall(*stream, 2, 2);
        FlexReceiveDataTestAccess::waterfall(*stream, 2, 1);
        FlexReceiveDataTestAccess::waterfall(*stream, 2, 1);
        FlexReceiveDataTestAccess::publishTelemetry(*stream);
    }, Qt::BlockingQueuedConnection);
    drain();
    check(radio.categoryStats(ReceiveStreamStats::Spectrum).late == 1
          && radio.categoryStats(ReceiveStreamStats::Waterfall).late == 2,
          "decoder late-packet counts reach model diagnostics through telemetry");
    check(radio.categoryStats(ReceiveStreamStats::Spectrum).errors == 0
          && radio.categoryStats(ReceiveStreamStats::Waterfall).errors == 0,
          "late-packet counts remain separate from sequence errors");
    backend->retireReceiveData();
    check(radio.categoryStats(ReceiveStreamStats::Spectrum).late == 1
          && radio.categoryStats(ReceiveStreamStats::Waterfall).late == 2,
          "retirement preserves cumulative late-packet counts");
}
void reorderTelemetry()
{
    RadioModel radio;
    auto* backend = dynamic_cast<FlexBackend*>(radio.backend());
    check(backend != nullptr, "Flex backend available for reorder telemetry");
    if (!backend) { return; }
    PanadapterStream* stream = backend->panStream();
    FlexReceiveDataTestAccess::begin(*backend);
    const auto publish = [&](bool initial) {
        QMetaObject::invokeMethod(stream, [&] {
            if (initial) {
                FlexReceiveDataTestAccess::ingest(*stream, 0, 0);
            } else {
                FlexReceiveDataTestAccess::ingest(*stream, 2, 1);
                FlexReceiveDataTestAccess::ingest(*stream, 1, 2);
                FlexReceiveDataTestAccess::ingest(*stream, 5, 3);
                FlexReceiveDataTestAccess::expire(*stream, 33);
            }
            FlexReceiveDataTestAccess::publishTelemetry(*stream);
        }, Qt::BlockingQueuedConnection);
        drain();
    };
    backend->selectReceiveAudioStream(0x04000008);
    publish(true);
    check(radio.packetTotalCount() == 0, "a disconnected backend cannot resume speaker delivery");
    // Exercise the worker's reorder counters independently of a live session.
    stream->selectSpeakerStream(0x04000008);
    publish(true);
    FlexReceiveDataTestAccess::resetScore(radio);
    publish(false);
    const auto counters = radio.categoryStats(ReceiveStreamStats::Audio);
    check(radio.packetDropCount() == 2 && radio.packetTotalCount() == 4
          && counters.errors == 2 && counters.reordered == 1 && counters.breaks == 1,
          "production reordering and missing counts cross the telemetry seam separately");
    check(FlexReceiveDataTestAccess::scoreGaps(radio) == 1,
          "the live Flex snapshot scores one gap for two missing packets");
    FlexReceiveDataTestAccess::resetScore(radio);
    check(FlexReceiveDataTestAccess::scoreGaps(radio) == 0,
          "reset establishes the gap baseline rather than the missing-packet baseline");
    const auto before = radio.audioStreamDiagnostics();
    check(before.size() == 1 && before.front().packets > 0,
          "per-stream audio diagnostics reach the model");
    QSemaphore resume;
    QMetaObject::invokeMethod(stream, [&] {
        resume.acquire();
        FlexReceiveDataTestAccess::rebind(*backend);
        stream->resetAudioStreamDiagnostics();
        FlexReceiveDataTestAccess::ingest(*stream, 6, 40);
    }, Qt::QueuedConnection);
    radio.resetAudioStreamDiagnostics();
    resume.release();
    QMetaObject::invokeMethod(stream, [] {}, Qt::BlockingQueuedConnection);
    const auto rebound = radio.audioStreamDiagnostics();
    check(rebound.size() == 1 && rebound.front().packets == 1,
          "a queued reset from the previous binding cannot clear the new stream");
    radio.resetAudioStreamDiagnostics();
    QMetaObject::invokeMethod(stream, [] {}, Qt::BlockingQueuedConnection);
    check(radio.audioStreamDiagnostics().isEmpty(), "the current binding can reset diagnostics");
    ReceiveStreamStats::Counters loss;
    loss.packets = 3;
    loss.errors = 2;
    check(loss.expectedPackets(ReceiveStreamStats::Spectrum) == 5
          && loss.lossPercent(ReceiveStreamStats::Spectrum) == 40.0,
          "diagnostic loss uses missing divided by received plus missing");
    check(loss.expectedPackets(ReceiveStreamStats::Dax) == 3
          && std::abs(loss.lossPercent(ReceiveStreamStats::Dax) - 200.0 / 3) < .001,
          "DAX keeps arrival-order sequence-break accounting");
    loss.packets = 0;
    check(loss.lossPercent(ReceiveStreamStats::Audio) == 100.0,
          "complete loss cannot exceed one hundred percent");
    loss.errors = 0;
    check(loss.lossPercent(ReceiveStreamStats::Audio) == 0.0,
          "empty diagnostic counters report zero loss");
}

}
int main(int argc, char** argv)
{
    TestSettingsProfile profile("flex-receive-path");
    QCoreApplication app(argc, argv);
    registrationLifecycle();
    anotherPictureInItsPlace();
    repeatedSessionStart();
    nestedDelivery();
    meterClock();
    latePacketTelemetry();
    reorderTelemetry();
    RadioModel radio;
    auto* backend = dynamic_cast<FlexBackend*>(radio.backend());
    check(backend != nullptr, "production Flex backend available");
    if (!backend) { return 1; }
    PanadapterStream* stream = backend->panStream();
    FlexReceiveDataTestAccess::begin(*backend);
    test::SeamThreadAffinityProbe affinity(backend);
    test::attachAllSeamSignals(affinity);
    QSignalSpy spectrum(&radio, &RadioModel::panFeedSpectrumReady);
    QSignalSpy waterfall(&radio, &RadioModel::panFeedWaterfallRowReady);
    QSignalSpy black(&radio, &RadioModel::panFeedWaterfallAutoBlackLevel);
    QSignalSpy ping(&radio, &RadioModel::pingReceived);
    QSignalSpy legacySpectrum(stream, &PanadapterStream::spectrumReady);
    QSignalSpy legacyWaterfall(stream, &PanadapterStream::waterfallRowReady);
    QSignalSpy legacyMeters(stream, &PanadapterStream::meterDataReady);
    constexpr quint32 pan = 0xf0000001;
    constexpr quint32 wf = 0xf2000001;
    stream->registerPanStream(pan);
    stream->registerWfStream(wf);
    backend->statusIngress()->deliverForTest(CommandParser::parseLine(QStringLiteral(
        "S0|meter 5.src=SLC#5.num=0#5.nam=LEVEL#5.unit=dBm#6.src=RAD#6.nam=PATEMP#6.unit=degC")));
    const auto produce = [&](quint32 sequence) {
        QMetaObject::invokeMethod(stream, [&, sequence] {
            FlexReceiveDataTestAccess::fft(*stream, pan, sequence);
            FlexReceiveDataTestAccess::waterfall(*stream, wf, sequence);
            FlexReceiveDataTestAccess::meters(*stream);
        }, Qt::BlockingQueuedConnection);
    };
    check(radio.dataLiveness().spectrumMs < 0, "no Flex spectrum before delivery");
    produce(1);
    check(spectrum.empty() && waterfall.empty(), "worker does not emit model or seam frames directly");
    drain();
    check(radio.dataLiveness().spectrumMs >= 0, "typed Flex delivery starts spectrum liveness");
    check(spectrum.size() == 1 && waterfall.size() == 1 && black.size() == 1,
          "one actual decoder delivery per plane, with no synthesized duplicate");
    check(legacySpectrum.empty() && legacyWaterfall.empty() && legacyMeters.empty(),
          "production Flex no longer publishes parallel raw outlets");
    if (!spectrum.empty()) {
        const QVector<float> bins = qvariant_cast<QVector<float>>(spectrum[0][1]);
        const SpectrumDecodeScale scale = qvariant_cast<SpectrumDecodeScale>(spectrum[0][3]);
        check(spectrum[0][0].toUInt() == pan && bins.size() == 4 && std::abs(bins[0] + 85.0644f) < .001f
              && scale.valid(), "FFT calibration and full-width identity preserved");
    }
    if (!waterfall.empty()) {
        check(waterfall[0][0].toUInt() == wf && waterfall[0][2].toDouble() < 0
              && qvariant_cast<QVector<float>>(waterfall[0][1]) == QVector<float>({100, 101, 102, 103})
              && black[0][1].toUInt() == 12345, "signed near-DC waterfall and black level preserved");
    }
    check(radio.meterModel().value(5) == -100 && radio.meterModel().value(6) == 50,
          "wire meter batch is normalized once and reaches model");
    FlexReceiveDataTestAccess::telemetry(*backend);
    drain();
    check(radio.packetTotalCount() == 50 && radio.packetDropCount() == 2
          && radio.categoryStats(ReceiveStreamStats::Spectrum).bytes == 2048,
          "diagnostics read backend snapshot");
    check(ping.empty(), "UDP telemetry is not a TCP ping confirmation");
    produce(2);
    produce(1);
    drain();
    check(spectrum.size() == 2 && waterfall.size() == 2
          && stream->categoryStats(PanadapterStream::CatFFT).late == 1
          && stream->categoryStats(PanadapterStream::CatWaterfall).late == 1,
          "late frames are discarded before the typed receive queues");
    spectrum.clear(); waterfall.clear(); black.clear();
    produce(3);
    drain();
    produce(4);
    stream->unregisterPanStream(pan); stream->registerPanStream(pan);
    stream->unregisterWfStream(wf); stream->registerWfStream(wf);
    drain();
    check(spectrum.size() == 1 && waterfall.size() == 1, "queued data fenced across ID reuse");
    produce(5);
    backend->retireReceiveData();
    drain();
    check(spectrum.size() == 1 && waterfall.size() == 1, "queued data fenced across session retirement");
    check(radio.packetTotalCount() == 50 && !radio.firstUdpPacketSeen()
          && radio.localUdpEndpoint() == "Not bound", "retirement preserves lifetime totals, clears live endpoint");
    FlexReceiveDataTestAccess::begin(*backend);
    stream->registerPanStream(pan); stream->registerWfStream(wf);
    const auto retireOnDelivery = QObject::connect(&radio, &RadioModel::panFeedSpectrumReady, &radio,
        [&] { backend->retireReceiveData(); });
    produce(6);
    drain();
    check(spectrum.size() == 2 && waterfall.size() == 1,
          "disconnect inside one delivery cancels remaining detached events");
    emit backend->disconnected();
    drain();
    check(affinity.violations().empty() && affinity.afterDisconnect().empty()
          && affinity.count("receiveSpectrumReady") >= 2
          && affinity.count("receiveWaterfallReady") >= 1
          && affinity.count("receiveMetersReady") >= 1,
          "non-vacuous Flex owner-thread and disconnect contract");
    // A late disconnect leaves the newer session's receive data flowing; the
    // session that ends retires it.
    // (A disconnect also clears the stream's registrations; one made afterwards
    // only takes while the receive session is live.)
    QObject::disconnect(retireOnDelivery);
    FlexReceiveDataTestAccess::begin(*backend);
    spectrum.clear();
    FlexReceiveDataTestAccess::lateDisconnect(radio);
    stream->registerPanStream(pan); stream->registerWfStream(wf);
    produce(7);
    drain();
    check(spectrum.size() == 1, "a late disconnect does not retire the newer session's receive data");
    check(radio.dataLiveness().spectrumMs >= 0, "a replacement session reports its own spectrum");
    FlexReceiveDataTestAccess::endingDisconnect(radio);
    stream->registerPanStream(pan); stream->registerWfStream(wf);
    produce(8);
    drain();
    check(spectrum.size() == 1, "the session that ends retires its receive data");
    check(radio.dataLiveness().spectrumMs < 0, "retired Flex frames cannot refresh liveness");
    std::cout << "flex_receive_path_test: " << failures << " failures\n";
    return failures ? 1 : 0;
}
