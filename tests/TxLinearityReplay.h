#pragma once

// Feeds recorded or synthetic signals to the linearity check through the
// production path, without a radio, a socket or a real clock.
//
//   signal -> DaxIqModel::feedRawIqPacket -> DaxIqWorker -> DaxIqChannelLease
//          -> TxLinearityModel -> LiveMonitor / IqStreamCapture -> snapshot
//   audio  -> TxAudioTap (what AudioEngine feeds) -> LiveMonitor -> snapshot
//
// Time moves only in frame(), 1/30 s a call, so the same input always gives the
// same pictures. A page or applet is shown by giving it `model`:
//
//   DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });
//   TxLinearityReplay replay;
//   panel.setModel(&replay.model);   // a visible view starts the measurement
//   replay.connectFeedback();
//   replay.play(noise(2.0));                 // the port before the over
//   replay.key(true);
//   replay.onFrame = [&] { save(panel.grab()); };
//   replay.play(voice);                      // complex samples at kRate, 0 Hz = pan center
//
// The two-tone test: replay.model.setLoadConfirmed(true);
// replay.model.startTwoToneTest(); then play(tones). The stand-in radio answers
// the tune command as a FLEX does and nothing leaves the process.
#include "FlexRadioStatusTestSupport.h"
#include "IqStatusFixture.h"
#include "PanControlTestFixture.h"
#include "TxLinearityTestSignals.h"

#include "core/txlinearity/TxAudioTap.h"
#include "models/BandPlanManager.h"
#include "models/DaxIqModel.h"
#include "models/MeterModel.h"
#include "models/TransmitModel.h"
#include "models/TxLinearityModel.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <vector>

struct TxLinearityReplay : AetherSDR::PanControlFixture {
    using Samples = std::vector<std::complex<double>>;
    static constexpr double kRate = 192000.0;
    static constexpr double kAudioRate = 24000.0;
    static constexpr int kFrameSamples = 6400;      // 1/30 s
    static constexpr double kCarrierHz = 12000.0;   // 14.112 MHz on a pan at 14.100

    const QString pan = QStringLiteral("0x40000001");
    qint64 nowMs = 1'770'000'000'000;
    double frameFractionMs = 0.0;
    std::shared_ptr<AetherSDR::txlin::TxAudioTap> tap = std::make_shared<AetherSDR::txlin::TxAudioTap>();
    bool aetherTxInPath = true;
    bool metersAlive = true;
    bool acceptTune = true;
    bool confirmUnkey = true;
    bool echoTuneMode = true;
    QStringList wire;                               // tune generator and keying, in the order they left
    double swr = 1.2;
    QStringList txCommands;                         // every keying command that was written
    QString tuneMode;                               // the last tune generator asked for
    QString radioTuneMode = QStringLiteral("single_tone");   // and the one that reached the radio
    std::function<void()> onFrame;
    int channel = 0;
    quint32 streamId = 0;
    std::size_t received = 0;                       // floats the model side has seen
    AetherSDR::BandPlanManager bandPlan;
    AetherSDR::TxLinearityModel model{radio};

    // `stepped` false: the real threads and timers, in real time.
    // `automatic` false: the operator asked for AetherTX's own output, so the
    // feedback waits for connectFeedback().
    explicit TxLinearityReplay(bool stepped = true, bool automatic = false) : m_stepped(stepped)
    {
        using namespace AetherSDR;
        backend->setTxCommandSinkForTest([this](const QString& command, const TxCoordinator::Command&) {
            txCommands << command;
            wire << command;
            if (command == QLatin1String("transmit tune 1") && acceptTune) {
                QMetaObject::invokeMethod(&radio, [this] { radioTuning(true); }, Qt::QueuedConnection);
            } else if (command == QLatin1String("transmit tune 0") && confirmUnkey) {
                QMetaObject::invokeMethod(&radio, [this] { radioTuning(false); }, Qt::QueuedConnection);
            }
            return true;
        });
        QObject::connect(&radio.daxIqModel(), &DaxIqModel::iqSamplesReady, &radio,
                         [this](int, const QVector<float>& iq, int) { received += std::size_t(iq.size()); });
        QObject::connect(&radio.transmitModel(), &TransmitModel::controlRequested, &radio,
                         [this](const TransmitControlRequest& request) {
            if (request.field == TransmitControlRequest::Field::TuneMode) {
                tuneMode = std::get<QString>(request.value);
                if (radio.isTxSessionClosing()) { return; }   // as RadioModel drops it
                wire << tuneMode;
                radioTuneMode = tuneMode;
                if (echoTuneMode) {
                    QMetaObject::invokeMethod(&radio, [this, mode = tuneMode] {
                        transmitStatus(QStringLiteral("transmit"), {{"tune_mode", mode}});
                    }, Qt::QueuedConnection);
                }
            }
        });
        // An injected backend is not wired to TransmitModel by RadioModel.
        QObject::connect(backend, &IRadioBackend::transmitChanged, &radio,
                         [this](const TransmitDelta& delta) { radio.transmitModel().applyChanges(delta); });
        publish(pan);
        status(QStringLiteral("display pan %1").arg(pan), {{"rxant", "ANT1"}});
        status(QStringLiteral("slice 0"),
               {{"in_use", "1"}, {"client_handle", "0x71"}, {"RF_frequency", "14.112"}, {"mode", "USB"},
                {"pan", pan}, {"tx", "1"}, {"txant", "ANT1"}, {"rxant", "ANT1"}});
        transmitStatus(QStringLiteral("transmit"), {{"lo", "100"}, {"hi", "2900"}, {"tunepower", "10"}, {"rfpower", "50"}});
        status(QStringLiteral("interlock"), {{"tx_client_handle", "0x71"}, {"state", "READY"}, {"tx_allowed", "1"}});
        MeterDef forward;
        forward.index = 1;
        forward.source = QStringLiteral("TX-");
        forward.name = QStringLiteral("FWDPWR");
        forward.unit = QStringLiteral("dBm");
        MeterDef ratio = forward;
        ratio.index = 2;
        ratio.name = QStringLiteral("SWR");
        ratio.unit = QStringLiteral("SWR");
        radio.meterModel().defineMeter(forward);
        radio.meterModel().defineMeter(ratio);

        bandPlan.setSegmentsForTest({{14.0, 14.35, {}, {}, {}}});
        model.setBandPlan(&bandPlan);
        model.setAudioTap(tap);
        model.setAetherTxInPath([this] { return aetherTxInPath; });
        if (m_stepped) {
            model.setStepped([this] { return nowMs; });
        }
        if (!automatic) {
            model.disconnectFeedback();
        }
        clear();
        txCommands.clear();
    }

    // The operator's click, and the radio's answers to it.
    bool connectFeedback(int rate = int(kRate))
    {
        clear();
        if (!model.connectFeedback(pan)) {
            return false;
        }
        return answerStream(0x120, rate);
    }

    // The radio's answer to a stream request: created, then bound to the pan.
    bool answerStream(quint32 id, int rate = int(kRate))
    {
        for (std::size_t i = backend->writes.size(); i-- > 0;) {
            const QString command = backend->writes[i].command;
            if (command.startsWith(QStringLiteral("stream create type=dax_iq"))) {
                channel = command.section(QStringLiteral("daxiq_channel="), 1).section(QLatin1Char(' '), 0, 0).toInt();
                streamId = id;
                backend->answer(i, {AetherSDR::RadioControlReply::Kind::Accepted, 0, QStringLiteral("0x%1").arg(id, 0, 16)});
                report(QStringLiteral("0x00000000"), rate);
                report(pan, rate);
                QCoreApplication::sendPostedEvents();
                return true;
            }
        }
        return false;
    }

    // The connection drops, and comes back, as the transport reports it.
    void dropConnection() { AetherSDR::TxOperationIntegrationTestAccess::disconnected(radio); }
    void reconnect() { AetherSDR::TxOperationIntegrationTestAccess::connected(radio); }

    void report(const QString& boundPan, int rate)
    {
        radio.daxIqModel().applyStreamDelta(iqStatus(streamId,
            {{"daxiq_channel", QString::number(channel)}, {"daxiq_rate", QString::number(rate)}, {"pan", boundPan}}));
    }

    // "transmit" and "apd" status lines, through the backend's decoder.
    void transmitStatus(const QString& object, const QMap<QString, QString>& values)
    { AetherSDR::observeRadioStatus(*backend, object, values); }

    // The operator's own transmission, as the radio reports it.
    void key(bool on)
    {
        status(QStringLiteral("interlock"), {{"tx_client_handle", "0x71"}, {"source", on ? "MIC" : ""},
                                             {"state", on ? "TRANSMITTING" : "READY"}});
        QCoreApplication::sendPostedEvents();
    }

    void radioTuning(bool on)
    {
        transmitStatus(QStringLiteral("transmit"), {{"tune", on ? "1" : "0"}});
        status(QStringLiteral("interlock"), {{"tx_client_handle", "0x71"}, {"source", on ? "TUNE" : ""},
                                             {"state", on ? "TRANSMITTING" : "READY"}});
    }

    void sendMeters()
    {
        radio.meterModel().updateValues({1, 2}, {qint16(40 * 128), qint16(std::lround(swr * 128.0))});
    }

    // One picture's worth of feedback, `count` samples from `iq`.
    void feedIq(const std::complex<double>* iq, std::size_t count, int rate = int(kRate))
    {
        constexpr std::size_t kPacket = 512;
        for (std::size_t at = 0; at < count; at += kPacket) {
            const std::size_t n = std::min(kPacket, count - at);
            QByteArray payload(qsizetype(n * 2 * sizeof(float)), Qt::Uninitialized);
            for (std::size_t i = 0; i < n; ++i) {
                qToLittleEndian(float(iq[at + i].real() * 32768.0), payload.data() + 8 * i);
                qToLittleEndian(float(iq[at + i].imag() * 32768.0), payload.data() + 8 * i + 4);
            }
            const std::size_t want = received + 2 * n;
            radio.daxIqModel().feedRawIqPacket(channel, payload, rate);
            QElapsedTimer guard;
            guard.start();
            while (received < want && guard.elapsed() < 2000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
            }
        }
    }

    void feedAudio(const double* mono, std::size_t count)
    {
        std::vector<std::int16_t> stereo(2 * count);
        for (std::size_t i = 0; i < count; ++i) {
            stereo[2 * i] = stereo[2 * i + 1] =
                std::int16_t(std::lround(std::clamp(mono[i], -1.0, 1.0) * 32767.0));
        }
        tap->pushStereo(stereo.data(), int(count));
    }

    void frame()
    {
        frameFractionMs += 1000.0 / 30.0;
        const qint64 whole = qint64(frameFractionMs);
        frameFractionMs -= double(whole);
        nowMs += whole;
        if (metersAlive && radio.isRadioTransmitting()) {
            sendMeters();
        }
        if (m_stepped) {
            model.step(1.0 / 30.0);
            QCoreApplication::sendPostedEvents();
        } else {
            QElapsedTimer wait;
            wait.start();
            while (wait.elapsed() < 30) { QCoreApplication::processEvents(QEventLoop::AllEvents, 5); }
        }
        if (onFrame) {
            onFrame();
        }
    }

    // Feedback signal, complex at kRate with 0 Hz at the panadapter's center.
    void play(const Samples& iq)
    {
        for (std::size_t at = 0; at + kFrameSamples <= iq.size(); at += kFrameSamples) {
            feedIq(iq.data() + at, kFrameSamples);
            frame();
        }
    }

    // AetherTX's own output, real at kAudioRate.
    void playAudio(const std::vector<double>& mono)
    {
        constexpr std::size_t kBlock = std::size_t(kAudioRate / 30.0);
        for (std::size_t at = 0; at + kBlock <= mono.size(); at += kBlock) {
            feedAudio(mono.data() + at, kBlock);
            frame();
        }
    }

    static Samples noise(double seconds, double sigma = 2e-5, unsigned seed = 7)
    {
        Samples x(std::size_t(seconds * kRate));
        txlin_test::addNoise(x, sigma, seed);
        return x;
    }

    // Interleaved little-endian float32 I/Q in -1..1 at kRate.
    static Samples load(const QString& path)
    {
        QFile file(path);
        Samples x;
        if (file.open(QIODevice::ReadOnly)) {
            const QByteArray raw = file.readAll();
            x.resize(std::size_t(raw.size() / 8));
            for (std::size_t i = 0; i < x.size(); ++i) {
                x[i] = {qFromLittleEndian<float>(raw.constData() + 8 * i),
                        qFromLittleEndian<float>(raw.constData() + 8 * i + 4)};
            }
        }
        return x;
    }

private:
    bool m_stepped;
};
