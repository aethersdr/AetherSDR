// Auto ESC on a radio (#8354): what it borrows, sets, leaves alone and gives
// back. The radio is made up: it combines two antennas as a FLEX-8600 does.

#include "FlexSetupStatusTestSupport.h"
#include "IqStatusFixture.h"
#include "PanControlTestFixture.h"
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "models/DaxIqModel.h"
#include "models/DiversityModel.h"
#include "models/MeterModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QJsonArray>
#include <QElapsedTimer>
#include <QtTest>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>

using namespace AetherSDR;
using Activity = DiversityModel::Activity;
using Cplx = std::complex<double>;

namespace {
const QString kPan = QStringLiteral("0x40000000");
const QString kHidden = QStringLiteral("0x40000001");
constexpr int kRate = 48000;
constexpr double kPi = std::numbers::pi;

struct Radio : PanControlFixture {
    DiversityModel model{radio};
    std::mt19937 rng{3};
    double t{0.0};
    double offset{2.0};
    double meter{0.0};
    bool apart{false};
    bool firstPoor{false};  // the second antenna alone is far better

    explicit Radio(bool licensed = true)
    {
        backend->setDaxTxClientHandleProviderForTest([] { return 0x71u; });
        backend->setAudioCommandSinkForTest([this](const QString& command, FlexBackend::CommandReply reply,
                                                   const AudioControlGuard& guard) {
            if (!guard.permits()) { return false; }
            backend->writes.push_back({command, [reply](const RadioControlReply& result) {
                if (reply) { reply(result.code, result.message); }
            }});
            return true;
        });
        FlexSetupStatusTestPeer::deliver(radio, QStringLiteral("license feature"),
            {{"name", "div_esc"}, {"enabled", licensed ? "1" : "0"}});
        status(QStringLiteral("radio"), {{"model", "FLEX-8600"}});
        publish(kPan, QStringLiteral("0x42000000"));
        status(QStringLiteral("display pan %1").arg(kPan), {{"center", "7.2"}, {"rxant", "ANT1"}});
        slice(0, true);
        slice(3, false);
        model.setSliceSource([this] { return radio.slice(0); });
        clear();
    }
    void slice(int id, bool parent)
    {
        status(QStringLiteral("slice %1").arg(id),
               {{"in_use", "1"}, {"client_handle", "0x71"}, {"pan", kPan}, {"RF_frequency", "7.200000"},
                {"mode", "USB"}, {"filter_lo", "300"}, {"filter_hi", "2700"}, {"rfgain", "8"},
                {"rxant", parent ? "ANT1" : "ANT2"}, {"diversity", "1"},
                {"diversity_parent", parent ? "1" : "0"}, {"diversity_child", parent ? "0" : "1"},
                {"tx", parent ? "1" : "0"}, {"active", parent ? "1" : "0"},
                {"esc", "0"}, {"esc_gain", "0.5"}, {"esc_phase_shift", "1.0"}});
    }
    SliceModel* parent() { return radio.slice(0); }
    void accept(const QString& start, const QString& body = {})
    {
        const QStringList all = backend->commands();
        for (qsizetype i = all.size() - 1; i >= 0; --i) {
            if (all[i].startsWith(start)) {
                backend->answer(static_cast<size_t>(i), {RadioControlReply::Kind::Accepted, 0, body});
                return;
            }
        }
        QFAIL(qPrintable(start + " was not sent: " + all.join(" / ")));
    }
    bool sent(const QString& part) { return !backend->commands().filter(part).isEmpty(); }
    void stream(int channel, quint32 id, const QString& pan)
    {
        radio.daxIqModel().applyStreamDelta(iqStatus(id, {{"daxiq_channel", QString::number(channel)},
            {"daxiq_rate", QString::number(kRate)}, {"pan", pan}}));
    }
    void lend()
    {
        model.setOn(true);
        QVERIFY2(model.isOn(), qPrintable(model.lastNote()));
        accept(QStringLiteral("stream create type=dax_iq daxiq_channel=4"), QStringLiteral("0x20000000"));
        stream(4, 0x20000000, kPan);
        status(QStringLiteral("display pan %1").arg(kHidden), {{"client_handle", "0x71"}, {"center", "7.2"}});
        status(QStringLiteral("display waterfall 0x42000001"), {{"client_handle", "0x71"}, {"panadapter", kHidden}});
        accept(QStringLiteral("display panafall create"), kHidden + QStringLiteral(",0x42000001"));
        for (const char* set : {"rxant=ANT2", "center=", "rfgain=8", "fps=", "daxiq_channel=3"}) {
            accept(QStringLiteral("display pan set %1 %2").arg(kHidden, QLatin1String(set)));
        }
        accept(QStringLiteral("stream create type=dax_iq daxiq_channel=3"), QStringLiteral("0x20000001"));
        stream(3, 0x20000001, kHidden);
        QTest::qWait(350);  // until both are taken to be where they were sent
    }
    // Both antennas and the meter, a tenth of a second at a time.
    void play(double seconds)
    {
        std::normal_distribution<double> gauss;
        const int n = kRate / 10;
        for (int p = 0; p < static_cast<int>(std::lround(seconds * 10)); ++p) {
            QVector<float> a(2 * n), b(2 * n);
            const Cplx w = std::polar<double>(parent()->escGain(), offset - parent()->escPhaseShift());
            const double talk = 0.5 + 0.5 * std::abs(std::sin(4.3 * t));
            double power = 0.0;
            for (int i = 0; i < n; ++i) {
                const double at = t + static_cast<double>(i) / kRate;
                Cplx wanted, near, bad;
                for (int k = 0; k < 6; ++k) {
                    wanted += std::polar(0.02 * talk, 2 * kPi * (400.0 + 371.0 * k) * at + k * k);
                    near += std::polar(0.2, 2 * kPi * (3400.0 + 363.0 * k) * at + 2.0 * k * k);
                    bad += std::polar(0.01, 2 * kPi * (430.0 + 357.0 * k) * at + 3.0 * k * k);
                }
                if (std::fmod(at, 0.7) < 0.25) { wanted = 0.0; }
                if (std::fmod(at, 0.9) < 0.2) { near = bad = 0.0; }
                const Cplx x = (firstPoor ? 0.05 : 1.0) * wanted + near + bad + (firstPoor ? 2e-2 : 1e-3) * Cplx(gauss(rng), gauss(rng));
                const Cplx y = firstPoor ? wanted + 1e-3 * Cplx(gauss(rng), gauss(rng)) : apart ? 0.05 * Cplx(gauss(rng), gauss(rng)) : 0.8 * wanted + Cplx(0.0, 0.7) * (near + bad) + 1e-3 * Cplx(gauss(rng), gauss(rng));
                a[2 * i] = float(x.real()); a[2 * i + 1] = float(x.imag());
                b[2 * i] = float(y.real()); b[2 * i + 1] = float(y.imag());
                power += std::norm(x + w * y);  // the meter covers more than the passband
            }
            const qint64 ns = 1'800'000'000'000'000'000 + static_cast<qint64>(std::llround(t * 1e9));
            t += 0.1;
            emit radio.daxIqModel().iqSamplesReady(4, a, kRate, ns);
            emit radio.daxIqModel().iqSamplesReady(3, b, kRate, ns);
            emit radio.meterModel().escLevelChanged(0, float(10.0 * std::log10(power / n + 1e-9)));
            QTest::qWait(12);
        }
    }
    bool until(Activity wanted, double seconds)
    {
        for (int i = 0; i < seconds * 5 && model.activity() != wanted; ++i) { play(0.2); }
        return model.activity() == wanted;
    }
    bool gaveBack()
    {
        return sent(QStringLiteral("display panafall remove %1").arg(kHidden))
            && sent(QStringLiteral("stream remove 0x20000000")) && sent(QStringLiteral("stream remove 0x20000001"))
            && sent(QStringLiteral("display pan set %1 daxiq_channel=0").arg(kPan));
    }
};
} // namespace

class DiversityModelTest : public QObject {
    Q_OBJECT
private slots:
    void itSaysWhatIsMissing()
    {
        {
            Radio r(false);
            QVERIFY(r.model.reasonAgainst().contains(QStringLiteral("license")));
            r.model.setOn(true);
            QVERIFY(!r.model.isOn() && !r.model.lastNote().isEmpty());
            QVERIFY(r.backend->commands().isEmpty());
        }
        Radio r;
        QCOMPARE(r.model.reasonAgainst(), QString());
        r.status(QStringLiteral("slice 3"), {{"rxant", "ANT1"}});
        QVERIFY(r.model.reasonAgainst().contains(QStringLiteral("ANT1")));
        r.status(QStringLiteral("slice 3"), {{"rxant", "ANT2"}});
        r.status(QStringLiteral("display pan %1").arg(kPan), {{"daxiq_channel", "2"}});
        QCOMPARE(r.model.reasonAgainst(), QString());  // set, but nobody receives it
        r.stream(2, 0x20000009, kPan);
        QVERIFY(r.model.reasonAgainst().contains(QStringLiteral("DAX IQ 2")));
    }

    void itMeasuresAndSteers()
    {
        Radio r;
        r.lend();
        QCOMPARE(r.model.activity(), Activity::Settling);
        QVERIFY(r.parent()->escEnabled());
        QCOMPARE(r.parent()->escPhaseShift(), 1.0f);  // untouched so far
        QVERIFY(r.until(Activity::Measuring, 5));
        QVERIFY(r.until(Activity::Steering, 5));
        r.play(2.0);
        // The neighbor, 0.7j on the second antenna, is what goes.
        const Cplx w = std::polar<double>(r.parent()->escGain(), r.offset - r.parent()->escPhaseShift());
        const double left = 20.0 * std::log10(std::abs(1.0 + w * Cplx(0.0, 0.7)));
        const double kept = 20.0 * std::log10(std::abs(1.0 + w * 0.8));
        qInfo("neighbor %.1f dB, wanted %.1f dB", left, kept);
        QVERIFY(left < -12.0 && kept > -3.0);
        QVERIFY(r.model.gainDb().value_or(0.0) > 3.0);
        QCOMPARE(r.radio.panadapters().size(), 1);

        // What a page shows of it, taken every half second.
        QTest::qWait(DiversityModel::kSampleMs + 100);
        QCOMPARE(r.model.antenna(false), QStringLiteral("ANT1"));
        QCOMPARE(r.model.antenna(true), QStringLiteral("ANT2"));
        QVERIFY(r.model.latest().has_value());
        const auto& seen = *r.model.latest();
        QCOMPARE(seen.picture.map.size(), std::size_t(72 * 21));
        QVERIFY(seen.picture.heardDb > seen.picture.firstDb + 3.0);
        QCOMPARE(float(seen.gain), r.parent()->escGain());
        // Nothing plays any more: a second sample since then is empty.
        const auto& history = r.model.history();
        const auto last = std::find_if(history.rbegin(), history.rend(), [](const auto& s) { return s.has_value(); });
        QVERIFY(last != history.rend() && last - history.rbegin() <= 1);
        QVERIFY((*last)->picture.map.empty());

        const float phase = r.parent()->escPhaseShift();
        r.model.setOn(false);
        QVERIFY(!r.model.latest().has_value());
        QVERIFY(r.gaveBack());
        QCOMPARE(r.parent()->escPhaseShift(), phase);  // what was found stays
        QVERIFY(r.model.lastNote().isEmpty());
    }

    void theSecondAntennaAlonePlaysTheLinkedSlice_data()
    {
        QTest::addColumn<bool>("muted");
        QTest::newRow("heard") << false;
        QTest::newRow("muted by the operator") << true;
    }
    void theSecondAntennaAlonePlaysTheLinkedSlice()
    {
        QFETCH(bool, muted);
        Radio r;
        r.status(QStringLiteral("slice 0"), {{"audio_level", "42"}, {"audio_pan", "30"}, {"audio_mute", muted ? "1" : "0"}});
        r.status(QStringLiteral("slice 3"), {{"audio_level", "0"}, {"audio_pan", "50"}, {"audio_mute", "1"}});
        r.firstPoor = true;
        r.lend();
        for (int i = 0; i < 60 && !r.model.isSecondAlone(); ++i) { r.play(0.2); }
        QVERIFY(r.model.isSecondAlone());
        SliceModel* linked = r.radio.slice(3);
        QVERIFY(!r.parent()->escEnabled() && r.parent()->audioMute());
        // What a FLEX-8600 says about it, a moment later.
        r.status(QStringLiteral("slice 0"), {{"audio_level", "42"}, {"audio_pan", "0"}, {"audio_mute", "1"}, {"esc", "0"}});
        r.status(QStringLiteral("slice 3"), {{"audio_level", "50"}, {"audio_pan", "100"}, {"audio_mute", "1"}});
        QCOMPARE(linked->audioMute(), muted);
        QCOMPARE(linked->audioPan(), 30);
        QCOMPARE(linked->audioGain(), 42.0f);
        QVERIFY(r.model.isOn());
        r.parent()->setAudioGain(35.0f);  // the operator's volume works on what is heard
        QCOMPARE(linked->audioGain(), 35.0f);
        QTest::qWait(3100);  // settled: from here on a change is the operator's
        QVERIFY(r.model.isSecondAlone());
        linked->setAudioMute(!muted);
        linked->setAudioGain(20.0f);
        QTest::qWait(250);
        QCOMPARE(linked->audioMute(), !muted);
        QCOMPARE(linked->audioGain(), 20.0f);
        linked->setAudioMute(muted);
        QTest::qWait(250);
        QVERIFY(r.model.isOn());
        r.model.setOn(false);
        QVERIFY(r.parent()->escEnabled());
        QCOMPARE(r.parent()->audioMute(), muted);
        QVERIFY(linked->audioMute());
        r.status(QStringLiteral("slice 0"), {{"audio_pan", "50"}, {"audio_mute", "1"}, {"esc", "1"}});  // late
        QCOMPARE(r.parent()->audioMute(), muted);
        QCOMPARE(r.parent()->audioPan(), 30);
        r.parent()->setAudioMute(!muted);  // and from then on the operator's
        QCOMPARE(r.parent()->audioMute(), !muted);
        QVERIFY(r.gaveBack());
    }

    void comparingPlaysOneAntennaAndGoesBack_data()
    {
        QTest::addColumn<QString>("end");
        for (const char* end : {"click", "retune", "off"}) { QTest::newRow(end) << QString::fromLatin1(end); }
    }
    void comparingPlaysOneAntennaAndGoesBack()
    {
        QFETCH(QString, end);
        Radio r;
        r.lend();
        r.model.setComparing(true);
        QVERIFY(!r.model.canCompare());  // nothing chosen yet
        QVERIFY(r.until(Activity::Measuring, 5));
        QVERIFY(r.until(Activity::Steering, 5));
        r.play(2.0);
        QTest::qWait(DiversityModel::kSampleMs + 100);
        QVERIFY(r.model.canCompare() && !r.model.isComparing());
        QVERIFY(r.parent()->escGain() > 0.0f);
        r.model.setComparing(true);
        r.play(1.0);
        QTRY_VERIFY(r.model.isComparing());
        QVERIFY(r.model.isOn());
        QVERIFY(r.model.isSecondAlone() || r.parent()->escGain() == 0.0f);
        if (end == QStringLiteral("click")) {
            r.model.setComparing(false);
            r.play(1.0);
            QTRY_VERIFY(!r.model.isComparing());
            QCOMPARE(r.model.activity(), Activity::Steering);  // no new measurement
        } else if (end == QStringLiteral("retune")) {
            r.parent()->setFilterWidth(300, 2400);
            QTRY_VERIFY(!r.model.isComparing());
        } else {
            r.model.setOn(false);
            QVERIFY(!r.model.isComparing() && r.gaveBack());
        }
        QVERIFY(!r.model.isSecondAlone());
        QVERIFY(r.parent()->escEnabled() && r.parent()->escGain() > 0.0f);
    }

    void theMemoryKeepsOnePerPlaceAndHeading()
    {
        EscMemory memory;
        const QString here = EscMemory::place(144.2, QStringLiteral("ANT1"), QStringLiteral("XVTA"));
        QVERIFY(!here.isEmpty());
        QVERIFY(here != EscMemory::place(144.2, QStringLiteral("XVTA"), QStringLiteral("ANT1")));
        QVERIFY(EscMemory::place(9.5, QStringLiteral("ANT1"), QStringLiteral("ANT2")).isEmpty());
        QVERIFY(!memory.recall(here, std::nullopt));
        QVERIFY(memory.remember(here, 358.0, {1.0, 0.5, false}));
        QVERIFY(!memory.remember(here, 358.0, {1.0, 0.5, false}));
        QVERIFY(!memory.recall(here, std::nullopt));  // which way isn't known
        QVERIFY(memory.remember(here, std::nullopt, {2.0, 1.0, true}));
        QVERIFY(memory.remember(here, 20.0, {3.0, 1.5, false}));
        QCOMPARE(memory.recall(here, 5.0)->gain, 0.5);    // across north
        QCOMPARE(memory.recall(here, 12.0)->gain, 1.5);   // the nearer one
        QVERIFY(memory.recall(here, 180.0)->second);      // none that way
        QVERIFY(memory.remember(here, 1.0, {1.0, 0.8, false}));  // the same heading
        QCOMPARE(memory.recall(here, 358.0)->gain, 0.8);
        QCOMPARE(memory.document()[here].toArray().size(), 3);
        QVERIFY(std::abs(memory.recall(here, 20.0)->phaseRad - 3.0) < 0.002);
        // What can't be a setting isn't taken for one.
        const EscMemory broken(QJsonObject{{here, QJsonArray{QJsonObject{{"gain", 7.0}, {"phaseDeg", 20.0}}, 5}}});
        QVERIFY(!broken.recall(here, std::nullopt));
    }

    void itStartsWithWhatWorkedLast()
    {
        Radio r;
        TxOperationIntegrationTestAccess::serial(r.radio, QStringLiteral("MEMORY-1"));
        const RadioSettingsScope scope = r.radio.settingsScope();
        r.lend();
        QVERIFY(!r.model.isRecalled());
        QCOMPARE(r.parent()->escGain(), 0.5f);
        QVERIFY(r.until(Activity::Steering, 10));
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 11000) { r.play(0.1); QTest::qWait(60); }
        QCOMPARE(r.model.activity(), Activity::Steering);
        const float phase = r.parent()->escPhaseShift();
        const float gain = r.parent()->escGain();
        r.model.setOn(false);
        const auto kept = EscMemory(scope.featureExact(EscMemory::kFeature))
            .recall(EscMemory::place(7.2, QStringLiteral("ANT1"), QStringLiteral("ANT2")), std::nullopt);
        QVERIFY(kept.has_value());
        QVERIFY(std::abs(kept->phaseRad - phase) < 0.01 && std::abs(kept->gain - gain) < 0.01);

        Radio again;  // the same radio, next time
        TxOperationIntegrationTestAccess::serial(again.radio, QStringLiteral("MEMORY-1"));
        again.lend();
        scope.removeFeature(EscMemory::kFeature);
        QVERIFY(again.model.isRecalled());
        QCOMPARE(again.model.activity(), Activity::Settling);
        QVERIFY(std::abs(again.parent()->escPhaseShift() - phase) < 0.01f);
        QVERIFY(std::abs(again.parent()->escGain() - gain) < 0.02f);
        QVERIFY(again.until(Activity::Measuring, 5));  // and measures all the same
    }

    void theLinkedSliceMayGoFirst_data()
    {
        QTest::addColumn<QString>("then");
        for (const char* then : {"rfgain=16", "rxant=XVTA", "center=7.25"}) { QTest::newRow(then) << QString::fromLatin1(then); }
    }
    void theLinkedSliceMayGoFirst()
    {
        // A band change takes both slices, and the panadapter moves in between.
        QFETCH(QString, then);
        Radio r;
        r.lend();
        r.status(QStringLiteral("slice 3"), {{"in_use", "0"}});
        QVERIFY(!r.radio.slice(3));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        r.status(QStringLiteral("display pan %1").arg(kPan), {{then.section('=', 0, 0), then.section('=', 1)}});
        r.parent()->setFilterWidth(300, 2400);
        QTRY_VERIFY(!r.model.isOn());
        QVERIFY(!r.model.lastNote().isEmpty());
    }

    void showingTheSecondAntennaChangesNothingElse()
    {
        Radio r;
        r.model.setSecondShown(true);
        QVERIFY(!r.model.isSecondShown());  // nothing to show yet
        r.lend();
        QVERIFY(r.until(Activity::Measuring, 5));
        QVERIFY(r.until(Activity::Steering, 5));
        r.model.setSecondShown(true);
        QVERIFY(r.model.isSecondShown());
        QCOMPARE(r.model.panId(), kPan);
        r.play(2.0);
        QCOMPARE(r.model.activity(), Activity::Steering);
        QCOMPARE(r.radio.panadapters().size(), 1);
        r.model.setSecondShown(false);
        QVERIFY(!r.model.isSecondShown() && r.model.isOn());
        r.model.setSecondShown(true);
        r.model.setOn(false);
        QVERIFY(!r.model.isSecondShown() && r.gaveBack());
    }

    void endingGivesTheMainSliceItsSoundBack_data()
    {
        QTest::addColumn<QString>("end");
        for (const char* e : {"linkedGone", "disconnect", "band", "kiwi", "kiwiNext"}) { QTest::newRow(e) << QString::fromLatin1(e); }
    }
    void endingGivesTheMainSliceItsSoundBack()
    {
        QFETCH(QString, end);
        Radio r;
        r.firstPoor = true;
        r.lend();
        for (int i = 0; i < 60 && !r.model.isSecondAlone(); ++i) { r.play(0.2); }
        QVERIFY(r.model.isSecondAlone() && r.parent()->audioMute());
        r.clear();
        if (end == "linkedGone") {
            r.status(QStringLiteral("slice 3"), {{"in_use", "0"}});
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QTRY_VERIFY(!r.model.isOn());
            QVERIFY(!r.parent()->audioMute());
            QVERIFY(!r.sent(QStringLiteral("esc=on")));
        } else if (end == "disconnect") {
            emit r.radio.aboutToDisconnect();
            QVERIFY(!r.model.isOn() && !r.parent()->audioMute() && r.gaveBack());
        } else if (end == "band") {
            emit r.radio.panBandAboutToDispatch(kPan);
            QVERIFY(!r.model.isOn() && !r.parent()->audioMute() && r.parent()->escEnabled());
            QVERIFY(r.sent(QStringLiteral("display panafall remove %1").arg(kHidden)));
        } else if (end == "kiwiNext") {
            r.model.makeWayForExternalReceiver(kPan);  // before it saves the mute
            QVERIFY(!r.model.isOn() && !r.parent()->audioMute() && r.gaveBack());
        } else {
            r.radio.slice(3)->setExternalReceiveAudioReplacementMute(true);
            QTRY_VERIFY(!r.model.isOn());
            QVERIFY(!r.parent()->audioMute() && !r.parent()->escEnabled());
            QVERIFY(!r.radio.slice(3)->audioMute());
            QVERIFY(r.model.reasonAgainst().contains("Kiwi"));
        }
    }
    void offWhileTransmittingATestSettingGoesToo()
    {
        Radio r;
        r.lend();
        QVERIFY(r.until(Activity::Measuring, 5));
        r.play(0.3);
        QVERIFY(r.parent()->escGain() != 0.5f);
        r.status(QStringLiteral("interlock"), {{"tx_client_handle", "0x71"}, {"source", "MIC"}, {"state", "TRANSMITTING"}, {"tx_allowed", "1"}});
        QVERIFY(r.radio.isRadioTransmitting());
        r.model.setOn(false);
        QCOMPARE(r.parent()->escGain(), 0.5f);
        QCOMPARE(r.parent()->escPhaseShift(), 1.0f);
    }
    void movedWhileItStartsTheSecondFollows()
    {
        Radio r;
        r.model.setOn(true);
        r.accept(QStringLiteral("stream create type=dax_iq daxiq_channel=4"), QStringLiteral("0x20000000"));
        r.stream(4, 0x20000000, kPan);
        r.status(QStringLiteral("display pan %1").arg(kPan), {{"center", "7.21"}});
        r.status(QStringLiteral("display pan %1").arg(kHidden), {{"client_handle", "0x71"}, {"center", "7.2"}});
        r.status(QStringLiteral("display waterfall 0x42000001"), {{"client_handle", "0x71"}, {"panadapter", kHidden}});
        r.accept(QStringLiteral("display panafall create"), kHidden + QStringLiteral(",0x42000001"));
        for (const char* set : {"rxant=ANT2", "center=", "rfgain=8", "fps=", "daxiq_channel=3"}) {
            r.accept(QStringLiteral("display pan set %1 %2").arg(kHidden, QLatin1String(set)));
        }
        QVERIFY(r.sent(QStringLiteral("display pan set %1 center=7.210000").arg(kHidden)));
    }
    void aChannelTheOperatorPicksStays()
    {
        Radio r;
        r.lend();
        r.clear();
        r.status(QStringLiteral("display pan %1").arg(kPan), {{"daxiq_channel", "1"}});
        r.model.setOn(false);
        QVERIFY(!r.sent(QStringLiteral("display pan set %1 daxiq_channel=0").arg(kPan)));
    }
    void lostSamplesDontSpoilTheMeasurement_data()
    {
        QTest::addColumn<bool>("measuring");
        QTest::newRow("measuring") << true;
        QTest::newRow("steering") << false;
    }
    void lostSamplesDontSpoilTheMeasurement()
    {
        QFETCH(bool, measuring);
        Radio r;
        r.lend();
        QVERIFY(r.until(Activity::Measuring, 5));
        if (!measuring) { QVERIFY(r.until(Activity::Steering, 5)); r.play(1.0); } else { r.play(0.3); }
        r.t += 0.5;  // lost
        r.play(0.2);
        if (measuring) {
            r.play(1.0);
            QCOMPARE(r.model.activity(), Activity::Settling);
            QVERIFY(r.until(Activity::Measuring, 5));
            QVERIFY(r.until(Activity::Steering, 5));
        } else {
            for (int i = 0; i < 15; ++i) { r.play(0.2); QCOMPARE(r.model.activity(), Activity::Steering); }
        }
        r.play(2.0);
        const Cplx w = std::polar<double>(r.parent()->escGain(), r.offset - r.parent()->escPhaseShift());
        QVERIFY(20.0 * std::log10(std::abs(1.0 + w * Cplx(0.0, 0.7))) < -12.0);
    }

    void unmutingTheMainSliceEndsIt()
    {
        Radio r;
        r.status(QStringLiteral("slice 0"), {{"audio_mute", "1"}});
        r.firstPoor = true;
        r.lend();
        for (int i = 0; i < 60 && !r.model.isSecondAlone(); ++i) { r.play(0.2); }
        QVERIFY(r.model.isSecondAlone());
        QTest::qWait(3100);
        r.parent()->setAudioMute(false);
        QVERIFY(!r.model.isOn());
        QVERIFY(!r.parent()->audioMute());
        QVERIFY(r.parent()->escEnabled());
    }

    // Nothing in common at first, as with a deaf antenna, then a signal on both.
    void linedUpLateItStillMeasures()
    {
        Radio r;
        r.lend();
        r.apart = true;
        QVERIFY(r.until(Activity::NoSignal, 5));
        QCOMPARE(r.parent()->escPhaseShift(), 1.0f);
        r.apart = false;
        QVERIFY(r.until(Activity::Measuring, 3));
        QVERIFY(r.until(Activity::Steering, 6));
    }

    void itLetsGoOfAControlThatIsMoved()
    {
        Radio r;
        r.lend();
        QVERIFY(r.until(Activity::Measuring, 5));
        // Our own settings, reported back late and rounded.
        const QString mine = QString::number(r.parent()->escPhaseShift(), 'f', 6);
        QVERIFY(r.until(Activity::Steering, 5));
        r.status(QStringLiteral("slice 0"), {{"esc_phase_shift", mine}});
        QVERIFY(r.model.isOn());
        r.parent()->setEscPhaseShift(5.0f);
        QVERIFY(!r.model.isOn() && !r.model.lastNote().isEmpty());
        QCOMPARE(r.parent()->escPhaseShift(), 5.0f);
        QVERIFY(r.gaveBack());
    }

    // The radio's answer to a new phase still has the gain from before. The same
    // gain set by the operator is a decision.
    void theValueFromBefore_data()
    {
        QTest::addColumn<bool>("byHand");
        QTest::newRow("reported") << false;
        QTest::newRow("set by hand") << true;
    }
    void theRadioMayStillHaveTheTest()
    {
        Radio r;
        r.lend();
        QVERIFY(r.until(Activity::Measuring, 5));
        for (int i = 0; i < 20 && r.parent()->escGain() == 0.5f; ++i) { r.play(0.1); }
        const QString phase = QString::number(r.parent()->escPhaseShift(), 'f', 6);
        // The answer to the phase. The one to the gain is still to come.
        r.status(QStringLiteral("slice 0"), {{"esc_phase_shift", phase}, {"esc_gain", "0.5"}});
        QCOMPARE(r.parent()->escGain(), 0.5f);
        QList<double> gains;
        connect(r.parent(), &SliceModel::controlRequested, this, [&gains](const SliceControlRequest& request) {
            if (request.field == SliceControlRequest::Field::EscGain) { gains.append(std::get<double>(request.value)); }
        });
        r.model.setOn(false);
        QCOMPARE(gains, QList<double>{0.5});
    }
    void anotherClientPutsItBack()
    {
        Radio r;
        r.lend();
        QVERIFY(r.until(Activity::Measuring, 5));
        for (int i = 0; i < 20 && r.parent()->escGain() == 0.5f; ++i) { r.play(0.1); }
        const QString phase = QString::number(r.parent()->escPhaseShift(), 'f', 6);
        const QString gain = QString::number(r.parent()->escGain(), 'f', 6);
        r.status(QStringLiteral("slice 0"), {{"esc_phase_shift", phase}, {"esc_gain", "0.5"}});
        r.status(QStringLiteral("slice 0"), {{"esc_phase_shift", phase}, {"esc_gain", gain}});
        QVERIFY(r.model.isOn());
        r.status(QStringLiteral("slice 0"), {{"esc_phase_shift", phase}, {"esc_gain", "0.5"}});
        QVERIFY(!r.model.isOn());
        QCOMPARE(r.parent()->escGain(), 0.5f);
    }
    void theValueFromBefore()
    {
        QFETCH(bool, byHand);
        Radio r;
        r.lend();
        QVERIFY(r.until(Activity::Measuring, 5));
        for (int i = 0; i < 20 && r.parent()->escGain() == 0.5f; ++i) { r.play(0.1); }
        QVERIFY(r.parent()->escGain() != 0.5f);
        if (byHand) {
            r.parent()->setEscGain(0.5f);
            QCOMPARE(r.parent()->escGain(), 0.5f);
        } else {
            r.status(QStringLiteral("slice 0"), {{"esc_phase_shift", QString::number(r.parent()->escPhaseShift(), 'f', 6)},
                                                 {"esc_gain", "0.5"}});
        }
        QCOMPARE(r.model.isOn(), !byHand);
    }

    // A Flex opens the second slice with its own defaults, in one report.
    void theSecondSliceOpensLikeTheFirst_data()
    {
        QTest::addColumn<QString>("what");
        for (const char* what : {"one pair", "two at once", "another one off", "first one closed", "first one replaced",
                                 "mode comes later", "automatic squelch", "not asked for"}) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }
    void theSecondSliceOpensLikeTheFirst()
    {
        QFETCH(QString, what);
        PanControlFixture r;
        QStringList sent;
        const auto sink = [&sent](const QString& command) { sent.append(command); };
        r.backend->setFirmwareVersionProvider([] { return QStringLiteral("4.3.16.42034"); });
        r.backend->setAutoAgcThresholdLicenseProvider([] { return true; });
        r.backend->setSliceCommandSinkForTest(sink);
        r.backend->setCommandSinkForTest([&](const QString& command, FlexBackend::CommandReply) { sink(command); return true; });
        r.backend->onWrite = sink;
        FlexSetupStatusTestPeer::deliver(r.radio, QStringLiteral("license feature"), {{"name", "auto_agc_t"}, {"enabled", "1"}});
        r.publish(kPan);
        using Values = QMap<QString, QString>;
        const auto slice = [&r](int id, Values more) {
            more.insert({{"in_use", "1"}, {"client_handle", "0x71"}, {"pan", kPan}, {"RF_frequency", "14.1"}, {"mode", "USB"}});
            r.status(QStringLiteral("slice %1").arg(id), more);
        };
        const Values first{{"audio_level", "29"}, {"audio_mute", "1"}, {"agc_mode", "slow"}, {"agc_threshold", "41"},
                           {"agc_threshold_mode", "auto"}};
        const auto child = [&slice](int id, int parent, bool mode) {
            Values v{{"diversity", "1"}, {"diversity_child", "1"}, {"diversity_index", QString::number(parent)},
                     {"audio_level", "50"}, {"audio_mute", "0"}, {"audio_pan", "100"}, {"agc_mode", "med"},
                     {"agc_threshold", "60"}};
            if (mode) { v.insert(QStringLiteral("agc_threshold_mode"), QStringLiteral("manual")); }
            slice(id, v);
        };
        slice(0, first);
        slice(2, first);
        if (what == QStringLiteral("automatic squelch")) {
            r.radio.slice(0)->setManualSquelch(true, 20);
            r.radio.slice(0)->setDisplayAutoSquelchMarginDb(15);
            r.radio.slice(0)->setDisplayAutoSquelch(true);
            r.radio.slice(0)->applyDisplayAutoSquelchLevel(47);
        }
        if (what != QStringLiteral("not asked for")) { r.radio.slice(0)->setDiversity(true); }
        if (what == QStringLiteral("two at once")) { r.radio.slice(2)->setDiversity(true); }
        if (what == QStringLiteral("another one off")) {
            slice(2, {{"diversity", "1"}, {"diversity_parent", "1"}, {"diversity_index", "5"}});
            r.radio.slice(2)->setDiversity(false);
        }
        if (what.startsWith(QStringLiteral("first one"))) { r.status(QStringLiteral("slice 0"), {{"in_use", "0"}}); }
        if (what == QStringLiteral("first one replaced")) { slice(0, {{"audio_level", "84"}}); }
        sent.clear();
        child(1, 0, what != QStringLiteral("mode comes later"));
        if (what == QStringLiteral("two at once")) { child(3, 2, true); }
        if (what == QStringLiteral("mode comes later")) {
            QCOMPARE(sent, QStringList());
            slice(1, {{"agc_threshold_mode", "manual"}});
        }
        if (what == QStringLiteral("automatic squelch")) {
            const SliceModel* second = r.radio.slice(1);
            QVERIFY(second->displayAutoSquelch() && second->squelchOn());
            QCOMPARE(second->squelchLevel(), 47);
            QCOMPARE(second->manualSquelchLevel(), 20);
            QCOMPARE(second->displayAutoSquelchMarginDb().value_or(0), 15);
            return;
        }
        QStringList wanted;
        if (!what.startsWith(QStringLiteral("first one")) && what != QStringLiteral("not asked for")) {
            for (const int id : what == QStringLiteral("two at once") ? QList<int>{1, 3} : QList<int>{1}) {
                for (const char* set : {"agc_mode=slow", "agc_threshold=41", "agc_threshold_mode=auto", "audio_level=29", "audio_mute=1"}) {
                    wanted.append(QStringLiteral("slice set %1 %2").arg(id).arg(QLatin1String(set)));
                }
            }
        }
        slice(1, {{"audio_level", "30"}});  // once only
        QCOMPARE(sent, wanted);
    }

    void anotherClientsChangeCountsToo()
    {
        Radio r;
        r.lend();
        r.status(QStringLiteral("slice 0"), {{"esc_gain", "1.7"}});
        QVERIFY(!r.model.isOn());
        QCOMPARE(r.parent()->escGain(), 1.7f);
    }

    void aTestSettingDoesNotStay()
    {
        Radio r;
        r.lend();
        QVERIFY(r.until(Activity::Measuring, 5));
        r.play(0.3);
        QVERIFY(r.parent()->escGain() != 0.5f);
        r.model.setOn(false);
        QCOMPARE(r.parent()->escGain(), 0.5f);
        QCOMPARE(r.parent()->escPhaseShift(), 1.0f);
    }

    void aRetuneStartsOver()
    {
        Radio r;
        r.lend();
        QVERIFY(r.until(Activity::Measuring, 5));
        r.clear();
        r.status(QStringLiteral("display pan %1").arg(kPan), {{"center", "7.21"}});
        QVERIFY(r.sent(QStringLiteral("display pan set %1 center=7.210000").arg(kHidden)));
        QTRY_COMPARE_WITH_TIMEOUT(r.model.activity(), Activity::Settling, 1000);
        QCOMPARE(r.parent()->escGain(), 0.5f);  // not a test setting
    }

    void whatEndsIt_data()
    {
        QTest::addColumn<int>("what");
        QTest::newRow("DIV off") << 0;
        QTest::newRow("ESC off, as a KiwiSDR does") << 1;
        QTest::newRow("a stream removed") << 2;
        QTest::newRow("the source removed") << 3;
        QTest::newRow("the second antenna changed") << 4;
        QTest::newRow("the slice closed") << 5;
    }
    void whatEndsIt()
    {
        QFETCH(int, what);
        Radio r;
        r.lend();
        r.clear();
        switch (what) {
        case 0: r.status(QStringLiteral("slice 0"), {{"diversity", "0"}, {"diversity_parent", "0"}}); break;
        case 1: r.parent()->setEscEnabled(false); break;
        case 2: r.radio.daxIqModel().handleStreamRemoved(0x20000001); break;
        case 3: r.remove(kHidden); break;
        case 4: r.status(QStringLiteral("slice 3"), {{"rxant", "RX_A"}}); break;
        case 5: r.status(QStringLiteral("slice 0"), {{"in_use", "0"}}); break;
        }
        QTRY_VERIFY_WITH_TIMEOUT(!r.model.isOn(), 1000);
        QVERIFY(!r.model.lastNote().isEmpty());
        QVERIFY(what == 3 || r.sent(QStringLiteral("display panafall remove %1").arg(kHidden)));
        QVERIFY(r.sent(QStringLiteral("stream remove 0x20000000")));
        r.clear();
        QTest::qWait(250);
        QVERIFY(!r.sent(QStringLiteral("esc=on")));  // never on again by itself
    }

    // The program ended while Auto ESC ran, and the radio restored it all.
    void whatACrashLeftIsGivenBack_data()
    {
        QTest::addColumn<QString>("difference");
        QTest::addColumn<bool>("removed");
        QTest::addColumn<bool>("shown");
        QTest::newRow("as it was left") << QString() << true << false;
        QTest::newRow("zoomed while shown") << "bandwidth=0.1" << true << true;
        QTest::newRow("another antenna") << "rxant=ANT1" << false << false;
        QTest::newRow("moved") << "center=7.1" << false << false;
        QTest::newRow("zoomed") << "bandwidth=0.1" << false << false;
        QTest::newRow("another DAX IQ channel") << "daxiq_channel=1" << false << false;
        QTest::newRow("a slice on it") << "slice" << false << true;
    }
    void whatACrashLeftIsGivenBack()
    {
        QFETCH(QString, difference);
        QFETCH(bool, removed);
        QFETCH(bool, shown);
        const auto note = [](Radio& r) {
            return r.radio.settingsScope().featureExact(QStringLiteral("AutoEsc"));
        };
        {
            Radio r;
            TxOperationIntegrationTestAccess::serial(r.radio, QStringLiteral("CRASH-1"));
            r.lend();
            QCOMPARE(note(r)["antenna"].toString(), QStringLiteral("ANT2"));
            if (shown) { r.model.setSecondShown(true); QVERIFY(r.model.isSecondShown()); }
            TxOperationIntegrationTestAccess::disconnected(r.radio);  // nothing could be given back
            r.backend->connected = false;
        }
        Radio r;
        TxOperationIntegrationTestAccess::serial(r.radio, QStringLiteral("CRASH-1"));
        QVERIFY(!note(r).isEmpty());
        r.publish(kHidden, QStringLiteral("0x42000001"));
        r.status(QStringLiteral("display waterfall 0x42000001"), {{"client_handle", "0x71"}, {"panadapter", kHidden}});
        QMap<QString, QString> is{{"center", "7.2"}, {"bandwidth", "0.2"}, {"rxant", "ANT2"}, {"daxiq_channel", "3"}};
        const QStringList parts = difference.split('=');
        if (parts.size() == 2) { is[parts[0]] = parts[1]; }
        r.status(QStringLiteral("display pan %1").arg(kHidden), is);
        if (difference == QLatin1String("slice")) {
            r.status(QStringLiteral("slice 1"), {{"in_use", "1"}, {"client_handle", "0x71"}, {"pan", kHidden},
                                                 {"RF_frequency", "7.2"}, {"mode", "USB"}});
        }
        r.status(QStringLiteral("display pan %1").arg(kPan), {{"daxiq_channel", "4"}});
        r.clear();
        emit r.radio.connectionStateChanged(true);
        QTRY_VERIFY_WITH_TIMEOUT(note(r).isEmpty(), 6000);
        QCOMPARE(r.sent(QStringLiteral("display pan remove %1").arg(kHidden)), removed);
        QVERIFY(!r.sent(QStringLiteral("display pan remove %1").arg(kPan)));
        QVERIFY(r.sent(QStringLiteral("display pan set %1 daxiq_channel=0").arg(kPan)));
    }

    void nothingChangesWhileAProfileLoads()
    {
        Radio r;
        r.lend();
        TxOperationIntegrationTestAccess::hold(r.radio);
        QTRY_COMPARE_WITH_TIMEOUT(r.model.activity(), Activity::Held, 1000);
        r.clear();
        r.play(3.0);
        QVERIFY(!r.sent(QStringLiteral("esc_")));
        TxOperationIntegrationTestAccess::flush(r.radio);
        QTRY_COMPARE_WITH_TIMEOUT(r.model.activity(), Activity::Settling, 1000);
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("diversity-model"));
    QCoreApplication app(argc, argv);
    if (!profile.isValid()) return 1;
    AppSettings::instance().load();
    DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });
    DiversityModelTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "diversity_model_test.moc"
