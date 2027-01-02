#include "core/RadioCertification.h"
#include "core/backends/AutoRfGainControl.h"

#include "core/RadioCertificationMath.h"
#include "core/AudioEngine.h"
#include "core/ClientQuindarTone.h"
#include "core/DigitalVoiceFeature.h"
#include "core/DigitalVoiceModeRegistry.h"
#include "core/LogManager.h"
#include "core/MemoryFieldValues.h"
#include "core/ClientTxTestTone.h"
#include "core/MeterSurfaces.h"
#include "core/PcmFrame.h"
#include "core/RigctlProtocol.h"
#include "core/SmartCatProtocol.h"
#include "core/TciProtocol.h"
#include "models/MeterModel.h"
#include "models/ModeVocabulary.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMap>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace AetherSDR {

using certmath::db;
using certmath::rms;
using certmath::tonePower;


namespace {

// Meter inventory table: unpublished rows show as "defined but never fed" or
// absent. No unit column: expected units live only in kMeterSurfaces
// (acceptedUnits), joined by key. A row with no surface entry gets no unit
// verdict.
struct MeterSpec {
    const char* source;
    const char* name;
    bool expectedOnHl2;      // physically producible by this radio class

    // Cannot carry a value unless the transmitter was keyed at all.
    //
    // TX:MICPEAK, TX:ALC and TX:COMPPEAK are computed host-side from the audio
    // heading for the modulator, so a key with the drive slider at zero feeds
    // all three — but a key the radio REFUSED feeds none of them, and the run
    // that exposed all of this had three refusals and reported the resulting
    // silence as three meters that are never fed.
    bool needsKey;

    // Cannot carry a value unless the PA actually produced forward power.
    //
    // A strictly stronger condition than needsKey, and the distinction is the
    // point: TX:SWR, TX:FWDPWR and TX:REFPWR measure RF that did not happen
    // even when the key went down cleanly. Reporting them as "defined but never
    // fed" after a silent key is a false finding whose own concern text
    // recommends deleting the meter.
    bool needsForwardPower;

    // Derived from the directional readings rather than measured directly, so
    // the producer may withhold it where the ratio would be noise even though
    // the radio is plainly transmitting (#7063). A meter marked here is
    // reported INCONCLUSIVE, naming the gate, when the run stayed below it —
    // never "defined but never fed", which reads as a defect and in this exact
    // case recommended deleting a working meter.
    //
    // Only the ratio carries this. TX:FWDPWR and TX:REFPWR are the inputs to
    // the gate, not subjects of it: they publish at any level, and a genuine
    // silence from either IS a defect worth reporting as one.
    bool gatedOnForwardCounts;

    const char* note;
};

// `note` is factual as of 2026-08-10, checked against Hl2Backend rather than
// remembered. Four rows previously described meters as unpublished or unwired
// that are both defined and fed, and were marked expectedOnHl2 = false while
// being present — which switched off the one check (`expectedButMissing`) that
// could notice them regressing.
//                              hl2   key    rf     gated
constexpr MeterSpec kMeterTable[] = {
    {"SLC", "LEVEL",    true,  false, false, false, "receive signal level"},
    {"TX",  "MICPEAK",  true,  true,  false, false, "pre-ALC microphone peak; host-side, so a "
                                             "zero-drive key still feeds it"},
    {"TX",  "SWR",      true,  true,  true,  true,  "ratio - meaningful uncalibrated, but only "
                                             "published above the forward-power floor"},
    {"TX",  "FWDPWR",   true,  true,  true,  false,  "published in dBm as wattsToDbm(directional"
                                             "Watts(raw)) through the peak hold; the "
                                             "reference curve is uncalibrated, the meter "
                                             "is not absent"},
    {"TX",  "REFPWR",   true,  true,  true,  false,  "published in dBm as wattsToDbm(directional"
                                             "Watts(raw)); same uncalibrated curve as "
                                             "FWDPWR"},
    {"TX",  "ALC",      true,  true,  false, false, "host ALC; MeterModel::swAlc() consumes it "
                                             "and the Phone/CW ALC gauges render it"},
    // Host ALC gain, distinct from TX:ALC (post-ALC peak, which sits near target):
    // this moves with how hard the stage works. Host-side, so a zero-drive key
    // feeds it (needsForwardPower false). Every kMeterSurfaces entry needs a row
    // here or its unit verdict is lost;
    // tests/meter_surfaces_test.cpp checks the join but is not in the PR CI gate
    // (.github/ci-test-gate.txt) — it runs on main pushes and weekly sanitizers.
    {"TX",  "ALCGAIN",  true,  true,  false, false, "gain the host ALC is applying, in dB; "
                                             "MeterModel::alcGainDb() consumes it and "
                                             "no GUI surface renders it yet (#5636)"},
    {"TX",  "COMPPEAK", true,  true,  false, false, "host speech processor, polled onto the "
                                             "meter at 20 Hz; reads 0 with PROC off, "
                                             "which is a value and not a silence; while "
                                             "the radio's own compressor runs, the "
                                             "modulator publishes it instead"},
    // The radio's voice stages (#7524): defined only while this radio's
    // TxProcessing row wants the stage, so not expected on every HL2; a stage
    // that is defined publishes while keyed with voice audio, in a voice mode.
    {"TX",  "EQPEAK",   false, true,  false, false, "radio's transmit EQ output peak (WDSP "
                                             "TXA_EQ_PK); defined only when the EQ is on"},
    {"TX",  "LEVELERGAIN", false, true, false, false, "gain the radio's leveler applies (WDSP "
                                             "TXA_LVLR_GAIN, sign turned); defined only "
                                             "when the leveler is on"},
    {"TX",  "CFCGAIN",  false, true,  false, false, "radio's CFC, loudest bin relative to its "
                                             "limit (WDSP TXA_CFC_GAIN); defined only "
                                             "when the CFC is on"},
    // Defined only while the passive amplifier measures through the feedback.
    {"TX",  "EXTFWD",   false, true,  true,  false, "amplifier output, peak, from the PureSignal "
                                             "feedback through a sampler; defined only while "
                                             "measuring, refused windows publish nothing"},
    {"RAD", "PATEMP",   true,  false, false, false, "rise under key is the check, not the value"},
    {"RAD", "+13.8A",   false, false, false, false, "no supply telemetry on this radio"},
};

// A gated meter MUST also need forward power, because stageMeterInventory()
// reaches the gate branch only after the needsForwardPower branch has declined
// — i.e. only on a run that radiated. A row with gated=true and
// needsForwardPower=false would take the gate branch on a run where the PA
// never enabled and tell the operator "the backend suppressed this meter, raise
// drive" — a confident statement about a meter from a run that transmitted
// nothing. The ordering is load-bearing, so the invariant is checked rather
// than described.
static_assert([] {
    for (const MeterSpec& spec : kMeterTable)
        if (spec.gatedOnForwardCounts && !spec.needsForwardPower)
            return false;
    return true;
}(), "a gatedOnForwardCounts meter must also set needsForwardPower");

// The run's keyed-receipt observer and the inventory verdict both follow the
// gated row, and the observer keeps a single flag. A second gated row would
// read the first one's receipts, so exactly one is allowed.
static_assert([] {
    int gated = 0;
    for (const MeterSpec& spec : kMeterTable)
        gated += spec.gatedOnForwardCounts ? 1 : 0;
    return gated == 1;
}(), "the keyed-receipt observer follows exactly one gatedOnForwardCounts row");

constexpr const MeterSpec& kGatedMeter = *[] {
    for (const MeterSpec& spec : kMeterTable)
        if (spec.gatedOnForwardCounts)
            return &spec;
    return static_cast<const MeterSpec*>(nullptr);
}();

}  // namespace

struct RadioCertification::SliceRunState {
    // Set while the tune stages drive the receiver. A key-down then ends them.
    bool receiveOnly = false;
    bool keyedWhileReceiving = false;
    // The filter the width probe replaced, until the probe puts it back.
    struct FilterRestore {
        QString mode;
        int lowHz = 0;
        int highHz = 0;
        quint64 userFilterEpoch = 0;
    };
    std::optional<FilterRestore> filterRestore;
    QPointer<SliceModel> slice;
    RadioControlSession session{};
    std::vector<double> ownedFrequencies;
    int ceiling = -1;
    bool requireSimplex = false;
    bool confirmedSimplex = false;
    bool duplexSuperseded = false;
    bool writingPower = false;
    bool powerChangedExternally = false;
    QString refusedBecause;
    bool owns(double mhz) const
    {
        return std::ranges::any_of(ownedFrequencies, [mhz](double f) {
            return std::abs(mhz - f) <= 1e-6;
        });
    }
    double originalFrequency = 0.0;
    QString originalMode;
    std::optional<double> requestedFrequency;
    std::optional<QString> requestedMode;
    QString commandedMode;   // as sent; a report can rename requestedMode first
    bool frequencyChangedExternally = false;
    bool modeChangedExternally = false;
    bool writingFrequency = false;
    bool writingMode = false;
    bool modeConfirmed = false;
};

RadioCertification::RadioCertification(RadioModel* radio, AudioEngine* audio,
                                       std::shared_ptr<TxController> controller)
    : m_radio(radio), m_audio(audio), m_txController(std::move(controller)) {}

void RadioCertification::spin(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

void RadioCertification::record(const QString& id, const QString& title,
                             const QJsonObject& measured,
                             const QString& observation,
                             const QString& concern,
                             const QString& reference,
                             bool meterDependent)
{
    QJsonObject stage{
        {QStringLiteral("id"), id},
        {QStringLiteral("title"), title},
        {QStringLiteral("measured"), measured},
        {QStringLiteral("observation"), observation},
    };
    if (meterDependent)
        stage[QStringLiteral("meterDependent")] = true;
    const QString lost = interruption();
    if (!lost.isEmpty() && id != QLatin1String("restore") && m_sliceRun
        && (m_sliceRun->requestedMode || m_sliceRun->requestedFrequency)) {
        stage[QStringLiteral("concern")] = QStringLiteral("INCONCLUSIVE — ") + lost;
    } else if (!concern.isEmpty()) {
        stage[QStringLiteral("concern")] = concern;
    }
    if (!reference.isEmpty())
        stage[QStringLiteral("reference")] = reference;
    m_stages.append(stage);
}

void RadioCertification::setKeyObserver(KeyObserver observer)
{
    m_onKey = std::move(observer);
}

bool RadioCertification::keyedNow() const
{
    if (!m_radio)
        return false;
    const auto& tx = m_radio->transmitModel();
    return tx.isTransmitting() || tx.isMox() || tx.isTuning();
}

bool RadioCertification::keyedDuringReceiveStage() const
{
    if (!m_sliceRun) { return false; }
    if (m_sliceRun->receiveOnly && keyedNow()) { m_sliceRun->keyedWhileReceiving = true; }
    return m_sliceRun->keyedWhileReceiving;
}

QString RadioCertification::interruption() const
{
    if (!m_sliceRun) { return {}; }
    if (!diagnosticSlice()) { return QStringLiteral("original slice or session unavailable"); }
    if (keyedDuringReceiveStage()) { return QStringLiteral("the transmitter was keyed"); }
    if (m_sliceRun->frequencyChangedExternally) { return QStringLiteral("operator or radio changed frequency"); }
    if (m_sliceRun->modeChangedExternally) { return QStringLiteral("operator or radio changed mode"); }
    return {};
}

bool RadioCertification::keyViaOperatorPath(bool on)
{
    if (!m_radio)
        return false;
    const TxCoordinator::Operation previous = m_radio->transmitOperation();
    const bool keyedBefore = keyedNow();

    if (on) {
        // The authorization controller is captured once for the diagnostic,
        // never fetched anew after one of its nested event-loop waits.
        if (m_sliceRun) {
            QString reason = interruption();
            if (reason.isEmpty() && m_sliceRun->requireSimplex
                && (!m_sliceRun->confirmedSimplex || m_sliceRun->duplexSuperseded
                    || diagnosticSlice()->repeaterOffsetDir() != QLatin1String("simplex"))) {
                reason = QStringLiteral("radio has not confirmed simplex or duplex changed");
            }
            if (reason.isEmpty() && m_sliceRun->ceiling >= 0
                && m_radio->transmitModel().rfPower() > m_sliceRun->ceiling) {
                reason = QStringLiteral("RF power exceeds the automation ceiling");
            }
            if (!reason.isEmpty()) {
                m_sliceRun->refusedBecause = reason;
                ++m_keyRefusals;
                return false;
            }
        }
        if (!m_txController || !m_txController->valid()
            || !m_txController->belongsTo(m_radio)) {
            ++m_keyRefusals;
            return false;
        }
        m_keyInput = m_txController->capture(TxController::Activity::Mox);
        if (!m_keyInput.start()) {
            ++m_keyRefusals;
            return false;
        }
        if (m_onKey) {
            m_onKey(true, previous, keyedBefore);
        }

        // CONFIRM THE KEY REACHED THE RADIO. requestPttOn returns void and
        // silently does nothing when runPttPreflight() refuses — a band-limit
        // block, a missing antenna, an interlock. Every stage below then
        // measures an unkeyed radio and reports its silence as a defect in
        // whatever it happens to be testing: "audio never reached the
        // modulator", "the transmitter is not producing RF". The diagnostic
        // would blame the chain for a refusal it never noticed.
        spin(250);
        if (!m_keyInput.valid() || !keyedNow()) {
            ++m_keyRefusals;
            if (m_onKey)
                m_onKey(false, previous, keyedBefore);
            return false;
        }
        return true;
    }

    m_keyInput.stop();

    // WAIT FOR THE RADIO TO ACTUALLY UNKEY BEFORE DISARMING THE WATCHDOG.
    //
    // With Quindar enabled in a phone mode, requestPttOff does NOT unkey: it
    // starts an outro tone and defers the real dispatchMoxOff() behind a
    // single-shot QTimer for the outro duration. Firing m_onKey(false)
    // immediately therefore disarmed the force-unkey watchdog while the radio
    // was still transmitting — the backstop switched off during the one window
    // it exists to cover.
    for (int waited = 0; waited < 2500 && keyedNow(); waited += 100)
        spin(100);

    if (m_onKey)
        m_onKey(false, previous, keyedBefore);
    return !keyedNow();
}

QJsonObject RadioCertification::meterSnapshot() const
{
    QJsonObject out;
    if (!m_radio)
        return out;
    const auto& meters = m_radio->meterModel();
    // FRESHNESS MATTERS MORE THAN VALUE. MeterModel keeps last-known readings
    // and never clears them, so "is there forward power now" answered from a
    // bare value() is really "was there ever". That produced a false carrier
    // report: the SWR left over from the previous keyed stage was read as
    // evidence of a carrier while the transmitter was sending silence.
    //
    // Anything older than this is reported but marked stale, and the stages that
    // draw conclusions ignore it.
    constexpr qint64 kFreshMs = 3000;
    auto put = [&](const char* key, const char* source, const char* name) {
        const int idx = meters.findMeter(QString::fromLatin1(source),
                                         QString::fromLatin1(name));
        if (idx < 0)
            return;
        const qint64 age = meters.valueAgeMs(idx);
        if (age < 0)
            return;
        out[QString::fromLatin1(key)] = static_cast<double>(meters.value(idx));
        out[QString::fromLatin1(key) + QStringLiteral("AgeMs")] = static_cast<double>(age);
        if (age > kFreshMs)
            out[QString::fromLatin1(key) + QStringLiteral("Stale")] = true;
    };
    put("micPeakDbfs", "TX", "MICPEAK");
    put("swr", "TX", "SWR");
    put("paTempC", "RAD", "PATEMP");
    put("sLevelDbm", "SLC", "LEVEL");
    return out;
}

bool RadioCertification::armCapture(int durationMs, const QStringList& points, QString* why)
{
    if (!m_audio) {
        if (why)
            *why = QStringLiteral("no audio engine");
        return false;
    }
    const QJsonObject r = m_audio->startAutomationAudioCapture(durationMs, points);
    if (r.value(QStringLiteral("ok")).toBool())
        return true;
    if (why) {
        *why = r.value(QStringLiteral("error")).toString();
        if (why->isEmpty())
            *why = QStringLiteral("the audio engine refused the capture");
    }
    return false;
}

QString RadioCertification::captureUnavailableConcern(const QString& why)
{
    return QStringLiteral(
        "INCONCLUSIVE — audio capture unavailable: %1. Nothing was recorded, so "
        "this stage measured nothing; it says nothing about the antenna, the "
        "signal or the receiver").arg(why);
}

QJsonObject RadioCertification::renderedSnapshot() const
{
    QJsonObject out;
    if (!m_radio)
        return out;
    const auto& meters = m_radio->meterModel();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    auto ageOf = [now](qint64 stamp) { return stamp > 0 ? now - stamp : qint64(-1); };

    // FORWARD POWER, gated the way RigctlProtocol gates RFPOWER_METER_WATTS:
    // suppress a cached last-transmit value rather than presenting it as
    // current. The value reported is fwdPowerInstant(), which is what the TX
    // Controls power gauge binds to, so this is the gauge's number and not the
    // seam's dBm.
    const qint64 fwdAge = ageOf(meters.fwdPowerUpdatedAtMs());
    const bool fwdLive = fwdAge >= 0 && fwdAge <= MeterModel::kTxMeterStaleMs;
    out[QStringLiteral("fwdPowerWatts")] =
        fwdLive ? QJsonValue(static_cast<double>(meters.fwdPowerInstant())) : QJsonValue();
    out[QStringLiteral("fwdPowerAgeMs")] = static_cast<double>(fwdAge);
    out[QStringLiteral("fwdPowerLive")] = fwdLive;

    // SWR through swrIfLive(), which is THE liveness predicate — the same one
    // behind the signals' swrValid flag, both snapshot arrays and the bridge
    // scalar. Reading swr() raw returns m_swr's 1.0f initialiser, so a meter
    // that has never been fed and a perfect match are indistinguishable, and
    // this probe reported "1.0" in the same object that reported "never fed".
    const std::optional<float> liveSwr = meters.swrIfLive();
    out[QStringLiteral("swr")] =
        liveSwr ? QJsonValue(static_cast<double>(*liveSwr)) : QJsonValue();
    out[QStringLiteral("swrAgeMs")] = static_cast<double>(ageOf(meters.swrUpdatedAtMs()));
    out[QStringLiteral("swrLive")] = liveSwr.has_value();

    // ALC has no liveness predicate on the model — the Phone/CW gauges are
    // signal-driven and simply keep displaying the last value they were sent.
    // That is exactly §1.11's stale reading, so age it from the meter's own
    // timestamp here rather than reporting a bare float. Reported unaged, an
    // ALC value left over from the previous key reads as a live one.
    const int alcIdx = meters.findMeter(QStringLiteral("TX"), QStringLiteral("ALC"));
    const qint64 alcAge = alcIdx >= 0 ? meters.valueAgeMs(alcIdx) : -1;
    const bool alcLive = alcAge >= 0 && alcAge <= MeterModel::kTxMeterStaleMs;
    out[QStringLiteral("alcDbfs")] =
        alcLive ? QJsonValue(static_cast<double>(meters.swAlc())) : QJsonValue();
    out[QStringLiteral("alcValue")] =
        alcLive ? QJsonValue(static_cast<double>(meters.alcValue())) : QJsonValue();
    out[QStringLiteral("alcUnit")] = meters.alcUnit();
    out[QStringLiteral("alcAgeMs")] = static_cast<double>(alcAge);
    out[QStringLiteral("alcLive")] = alcLive;
    return out;
}

void RadioCertification::beginSwrObservation()
{
    QObject::disconnect(m_swrConnection);
    m_keyedSwrReceived = false;
    m_swrBackend = m_radio ? m_radio->backend() : nullptr;
    m_swrBaseline = m_swrBackend ? m_swrBackend->healthSnapshot().swrPublication : std::nullopt;
    if (!m_swrBaseline) { return; }

    const MeterModel& meters = m_radio->meterModel();
    m_swrConnection = QObject::connect(&meters, &MeterModel::meterUpdated, &m_swrObserver,
        [this](int index, float) {
            if (m_keyedSwrReceived || !m_radio) { return; }
            const MeterDef* def = m_radio->meterModel().meterDef(index);
            if (!def || def->source != QLatin1String(kGatedMeter.source)
                || def->name != QLatin1String(kGatedMeter.name)) {
                return;
            }
            const auto current = currentSwrPublication();
            m_keyedSwrReceived = current && current->keyed
                && current->gateClears > m_swrBaseline->gateClears;
        });
}

std::optional<RadioCertification::SwrPublication> RadioCertification::currentSwrPublication() const
{
    if (!m_swrBaseline || !m_radio || !m_swrBackend || m_radio->backend() != m_swrBackend) {
        return std::nullopt;
    }
    const auto current = m_swrBackend->healthSnapshot().swrPublication;
    if (!current || current->connection != m_swrBaseline->connection
        || current->epoch != m_swrBaseline->epoch) {
        return std::nullopt;
    }
    return current;
}

void RadioCertification::observeKeyedRf()
{
    if (!m_radio)
        return;
    const auto& meters = m_radio->meterModel();
    ++m_keyedWindows;

    // A radio that defines no forward-power meter cannot answer the question,
    // and that is a different state from one that answered zero. Recorded so
    // the verdict can say WHICH.
    if (meters.findMeter(QStringLiteral("TX"), QStringLiteral("FWDPWR")) < 0)
        return;
    m_fwdPowerMeterDefined = true;

    const qint64 stamp = meters.fwdPowerUpdatedAtMs();
    if (stamp <= 0)
        return;
    const qint64 age = QDateTime::currentMSecsSinceEpoch() - stamp;
    if (age > MeterModel::kTxMeterStaleMs)
        return;   // a reading from a previous key proves nothing about this one
    ++m_keyedRfSamples;
    m_keyedFwdWattsMax = std::max(m_keyedFwdWattsMax,
                                  static_cast<double>(meters.fwdPowerInstant()));

    // THE DRIVE THIS RUN ACTUALLY KEYED AT, captured here because here is the
    // only place it is still true: the keyed stages restore the operator's
    // power on exit, and the run may have clamped it to an automation ceiling,
    // so reading it when the verdict is written reads the wrong number. It
    // changes the REMEDY, not the verdict — "raise drive" is useless advice at
    // 100 %, where a forward reading stuck below the gate points at the
    // detector or its scaling instead (the #5369 class).
    m_keyedDrivePercentMax = std::max(m_keyedDrivePercentMax,
                                      m_radio->transmitModel().rfPower());

    // Ask the BACKEND what it gates a derived meter on, and sample the raw
    // reading against it (#7063). Read from the health snapshot by key rather
    // than from any family header: a backend that publishes neither key leaves
    // both at -1 and nothing below changes for it.
    //
    // HOW MANY KEYED WINDOWS PASSED THE PRODUCER'S GATES is what the verdict
    // turns on. The backend counts the windows its own suppression decision let
    // through (everything but the reverse reading), so it is exact in BOTH
    // directions: 0 means SWR was never due and a silent meter is explained,
    // above 0 means it was due and a silent meter is a real defect. The window
    // peak cannot say the second thing: a peak above the floor can still be
    // withheld by the key-on and speech-pause gate. The count is cumulative over
    // the whole over, so sampling it a few times per run cannot miss a window.
    //
    // THE WINDOW PEAK is reported, never judged on. It tells an operator how far
    // below the gate the run sat ("peaked at 76 against 320" says raise drive a
    // lot, not a little); a max of sampled window peaks is enough for that.
    const SwrGateReading gate = readSwrGate();
    if (gate.gateCounts >= 0)
        m_swrGateCounts = gate.gateCounts;
    if (gate.clearsThisOver >= 0)
        m_swrGateClears = std::max(m_swrGateClears, gate.clearsThisOver);
    if (gate.peakCounts >= 0)
        m_keyedFwdCountsMax = std::max(m_keyedFwdCountsMax, gate.peakCounts);
}

RadioCertification::SwrGateReading RadioCertification::readSwrGate() const
{
    SwrGateReading out;
    if (!m_radio)
        return out;
    const IRadioBackend::HealthSnapshot health = m_radio->backendHealthSnapshot();
    auto intOf = [&health](const char* key) {
        const QVariant v = health.values.value(QLatin1StringView(key));
        if (!v.isValid() || v.isNull())
            return -1;
        bool ok = false;
        const int n = v.toInt(&ok);
        return ok ? n : -1;
    };
    out.gateCounts = intOf(IRadioBackend::HealthSnapshot::kSwrGateCounts);
    out.clearsThisOver = intOf(IRadioBackend::HealthSnapshot::kSwrGateClearsWhileKeyed);
    out.peakCounts = intOf(IRadioBackend::HealthSnapshot::kForwardWindowPeakRaw);
    return out;
}

RadioCertification::SwrAtKey RadioCertification::classifySwrAtKey(
    bool haveSwr, const SwrGateReading& gate, int drivePercent, double toneDbfs)
{
    if (haveSwr)
        return {QStringLiteral("reading"), QString()};

    // THE BACKEND DECLARES A GATE AND THIS OVER NEVER CLEARED IT. No SWR is then
    // the producer working as designed, and saying "no SWR reading" sends the
    // reader after a meter or a PA that are both fine. Named as its own result,
    // with the numbers that say how far off the stimulus was. The remedy is
    // stated, never applied: this tool does not raise power or level by itself.
    if (gate.gateCounts > 0 && gate.clearsThisOver == 0) {
        if (gate.peakCounts >= gate.gateCounts) {
            return {QStringLiteral("gate-withheld"), QStringLiteral(
                "SWR GATE WITHHELD THIS KEY: the forward peak reached %1 of the %2 "
                "counts the backend requires, but no window of this over passed "
                "its key-on and speech-pause gate. That is the backend working as "
                "designed, not a missing meter or missing RF; a longer key "
                "exercises it")
                .arg(gate.peakCounts).arg(gate.gateCounts)};
        }
        const QString peak = gate.peakCounts >= 0
            ? QString::number(gate.peakCounts) : QStringLiteral("an unpublished peak");
        const QString remedy = drivePercent >= 100
            ? QStringLiteral(
                  "Drive was already at 100%; a quiet stimulus can still leave "
                  "the forward reading below the gate. Check the selected tone "
                  "level and independently measured forward power before "
                  "concluding anything about the detector or its scaling; this "
                  "tool raises neither stimulus nor drive by itself")
            : QStringLiteral(
                  "To exercise SWR, raise the stimulus (tone=<dBFS>) or the drive "
                  "within the station's ceiling; this tool raises neither by itself");
        return {QStringLiteral("gate-not-reached"), QStringLiteral(
            "SWR GATE NOT REACHED AT THIS DRIVE: the backend publishes SWR only "
            "above %1 forward counts, and this key peaked at %2 with a %3 dBFS tone "
            "at %4% drive. No SWR here is the backend working as designed, not a "
            "missing meter or missing RF. %5")
            .arg(gate.gateCounts).arg(peak).arg(toneDbfs, 0, 'f', 1)
            .arg(drivePercent).arg(remedy)};
    }

    QString concern = QStringLiteral(
        "METER-DEPENDENT: no SWR reading while keyed. This is 'no SWR "
        "reading', NOT 'no RF' — the two are only the same thing once the "
        "meters phase has validated this radio's telemetry. Run "
        "'radiocert meters' before concluding anything about the PA");
    // Cleared and still silent is the case the gate cannot excuse; say so.
    if (gate.gateCounts > 0 && gate.clearsThisOver > 0)
        concern += QStringLiteral(
            ". %1 window(s) of this over cleared the backend's %2-count SWR gate, "
            "so SWR was due and was not published")
            .arg(gate.clearsThisOver).arg(gate.gateCounts);
    return {QStringLiteral("no-reading"), concern};
}

bool RadioCertification::keyedRfConfirmed() const
{
    return m_keyedRfSamples > 0 && m_keyedFwdWattsMax > kKeyedRfFloorWatts;
}

// ---------------------------------------------------------------------------
// Receive stages.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Meter stages. LAST, because nothing above may depend on them.
// ---------------------------------------------------------------------------

void RadioCertification::stageControlEffect(const Options& o, const QString& micSkipReason)
{
    // CONTROLS ARE CERTIFIED BY THEIR EFFECT, NEVER BY READBACK.
    //
    // A slider that reports the value it was handed proves only that the model
    // has a variable: a mode can read back perfectly while being demodulated as
    // something else. So each control here is moved by a known amount and the
    // CONSEQUENCE is measured.
    if (!m_audio || !m_radio)
        return;

    auto keyedMicPeak = [&](int micGainPercent) -> double {
        m_audio->setPcMicGain(micGainPercent);
        if (auto* t = m_audio->clientTxTestTone()) {
            t->setFrequencyHz(1000.0f); t->setLevelDb(-20.0f); t->setEnabled(true);
        }
        const bool keyed = keyViaOperatorPath(true);
        spin(o.settleMs);
        const QJsonObject s2 = meterSnapshot();
        // Evidence for the keyed-RF precondition, taken while the key is still
        // down. Every keyed window in the run contributes, because one silent
        // key does not prove the PA never enabled and one loud one is enough to
        // prove it did.
        if (keyed)
            observeKeyedRf();
        keyViaOperatorPath(false);
        // A STALE OR REFUSED READING IS NOT A MEASUREMENT. A frozen TX:MICPEAK
        // returns the same number at both gain settings, so the delta is 0 dB
        // and the stage fabricates "the control and the meter disagree about
        // what the gain is" — a confident finding about a control it never
        // observed. Same for a key the radio refused.
        if (auto* t = m_audio->clientTxTestTone()) t->setEnabled(false);
        spin(700);
        if (!keyed || s2.value(QStringLiteral("micPeakDbfsStale")).toBool())
            return -999.0;
        return s2.value(QStringLiteral("micPeakDbfs")).toDouble(-999.0);
    };

    // This stage does not exercise the RF power slider. A halving stimulus is
    // unusable on HL2: the gateware decodes only the drive register's top nibble
    // (44 % and 50 % both map to nibble 7), and HL2FilterE3 is nonlinear, so the
    // ratio doesn't cancel (measured −4.44 dB for 100→50 %, −2.33 dB for 50→25 %).
    // The power row is certified by monotonicity instead.
    QJsonObject m{{QStringLiteral("rfPowerExercised"), false}};
    QStringList problems;

    // Only the mic-gain half keys. A run that cannot transmit skips it, writes
    // no mic gain, and still runs the receive-only RF gain probe below.
    if (!micSkipReason.isEmpty()) {
        m[QStringLiteral("micGainExercised")] = false;
        m[QStringLiteral("micGainNotExercised")] = micSkipReason;
    } else {
        // What the engine had, not the saved PcMicGain: a host-modulating radio
        // keeps its own level (gui/PcMicGain.h).
        const int restoreMic = m_audio->pcMicGain();
        const double micFull = keyedMicPeak(100);
        const double micHalf = keyedMicPeak(50);
        m_audio->setPcMicGain(restoreMic);

        // Halving a linear gain is -6.02 dB. This is arithmetic, not a guess about
        // the radio, which is what makes it a usable threshold on hardware nobody
        // has characterised.
        const double micDelta = micFull - micHalf;
        m[QStringLiteral("micGain100Dbfs")] = micFull;
        m[QStringLiteral("micGain50Dbfs")] = micHalf;
        m[QStringLiteral("micGainDeltaDb")] = micDelta;
        m[QStringLiteral("micGainExpectedDb")] = -6.02;

        if (micFull < -998.0 || micHalf < -998.0)
            problems << QStringLiteral("no mic peak reading — cannot certify mic gain by effect");
        else if (std::fabs(micDelta - 6.02) > 1.5)
            problems << QStringLiteral(
                "halving mic gain moved the transmitted level by %1 dB, not the 6.0 dB "
                "a linear halving must produce — the control and the meter disagree "
                "about what the gain is")
                .arg(micDelta, 0, 'f', 1);
    }

    // RF gain, certified by effect, no family gate. Seam path: rfGainChanged ->
    // RadioModel::setPanRfGainFor -> backend (HL2: MetisClient::setLnaGainDb, AD9866
    // 0x0a[5:0]). Expected S-meter delta is ZERO (Hl2DbReference tracks the gain),
    // but a delta can't distinguish a stuck register from
    // converter noise on a quiet band, so it's reported as evidence; the verdict
    // rests on the echo (applyLnaGainDb echoes the applied, clamped value). The
    // effect half needs raw pre-reference dBFS, not on the seam.
    auto settledSLevel = [&]() -> double {
        // LET THE EMA CATCH UP: every WDSP sample is smoothed
        // (decay alpha 0.15 at ~47 samples/s, so ~0.7 s to settle) and one is
        // published per 100 ms gate. A reading taken straight after the step is
        // a blend of both gain settings, which halves the delta and lands it
        // exactly between the two hypotheses this check distinguishes.
        spin(1200);
        const QJsonObject s = meterSnapshot();
        if (s.value(QStringLiteral("sLevelDbmStale")).toBool())
            return -999.0;
        return s.value(QStringLiteral("sLevelDbm")).toDouble(-999.0);
    };

    const QString panId = m_radio->panId();
    PanadapterModel* pan = panId.isEmpty() ? nullptr : m_radio->panadapter(panId);
    if (!pan) {
        m[QStringLiteral("rfGainExercised")] = false;
        m[QStringLiteral("rfGainNotExercised")] = QStringLiteral(
            "no active panadapter, so the route the operator's RF Gain slider "
            "actually uses does not exist to be driven");
    } else {
        // Disarm auto RF gain for this ~2.8 s probe: a loop moving the gain would make
        // `echoed != target` (a false "control did not reach the backend") and
        // invalidate startGain. Restored on every exit path. Only re-armed if it was
        // ARMED before; a run must never switch the feature on.
        auto* autoGain = m_radio->autoRfGain();
        const bool autoGainWasOn = autoGain && autoGain->isArmed();
        if (autoGainWasOn) {
            autoGain->setArmed(false);
            spin(200);
        }
        const int startGain = pan->rfGain();
        const int low = pan->rfGainLow();
        const int high = pan->rfGainHigh();
        // 8 dB: large enough to clear S-meter noise, small enough to leave the
        // front end somewhere ordinary. Bounded by the range the BACKEND
        // published rather than a constant pasted from one radio — the HL2
        // reports -12..+48 in 1 dB steps against the model's Flex-shaped default.
        constexpr int kProbeStepDb = 8;
        int target = startGain + kProbeStepDb;
        if (target > high)
            target = startGain - kProbeStepDb;
        target = qBound(low, target, high);
        const int stepDb = target - startGain;

        // AGC-T is referred to the LNA gain by the backend (Hl2DbReference::
        // agcCeilingDb), so a gain change must leave the operator's 0..100 AGC-T
        // untouched. The derived ceiling isn't on the seam; this certifies only that
        // the operator's number did not move. Expected delta zero.
        const QPointer<SliceModel> agcSlice(diagnosticSlice());
        const int agcTBefore = agcSlice ? agcSlice->agcThreshold() : -1;

        const double before = settledSLevel();
        m_radio->setPanRfGainFor(panId, target);
        const double after = settledSLevel();
        const int echoed = pan->rfGain();
        const int agcTAfter = agcSlice ? agcSlice->agcThreshold() : -1;
        m_radio->setPanRfGainFor(panId, startGain);   // leave it where we found it
        spin(400);
        // Re-arm after the gain is restored. Re-fetch the pointer: it is borrowed per
        // call (AutoRfGainControl.h), and spin() has run event loops since, where a
        // link drop can reset m_backend and leave the old pointer dangling.
        if (autoGainWasOn) {
            if (auto* ag = m_radio->autoRfGain()) {
                ag->setArmed(true);
            }
        }
        m[QStringLiteral("autoRfGainSuspended")] = autoGainWasOn;

        const bool haveLevels = before > -998.0 && after > -998.0;
        const double delta = after - before;
        m[QStringLiteral("rfGainExercised")] = stepDb != 0;
        m[QStringLiteral("rfGainStartDb")] = startGain;
        m[QStringLiteral("rfGainRequestedDb")] = target;
        m[QStringLiteral("rfGainEchoedDb")] = echoed;
        m[QStringLiteral("rfGainReachedBackend")] = echoed == target;
        m[QStringLiteral("rfGainStepDb")] = stepDb;
        m[QStringLiteral("sLevelBeforeDbm")] = before > -998.0 ? QJsonValue(before) : QJsonValue();
        m[QStringLiteral("sLevelAfterDbm")] = after > -998.0 ? QJsonValue(after) : QJsonValue();
        m[QStringLiteral("sLevelDeltaDb")] = haveLevels ? QJsonValue(delta) : QJsonValue();
        // Zero, and see above for why it is not the step size — and for why a
        // reading near sLevelDeltaIfRegisterNotWrittenDb is NOT reported as a
        // defect. Both numbers are published so a reader can place the measured
        // delta between them instead of being handed a verdict the measurement
        // cannot support.
        m[QStringLiteral("sLevelExpectedDeltaDb")] = 0.0;
        m[QStringLiteral("sLevelDeltaIfRegisterNotWrittenDb")] = -stepDb;
        m[QStringLiteral("sLevelDeltaIsConclusive")] = false;
        m[QStringLiteral("sLevelDeltaCaveat")] = QStringLiteral(
            "a delta near %1 dB has two causes that this measurement cannot "
            "separate: the LNA register never took the value, or the reading is "
            "dominated by converter noise that does not rise with the gain. Only "
            "the raw pre-reference dBFS distinguishes them and the seam does not "
            "expose it").arg(-stepDb);
        if (agcSlice) {
            m[QStringLiteral("agcThresholdBefore")] = agcTBefore;
            m[QStringLiteral("agcThresholdAfter")] = agcTAfter;
            m[QStringLiteral("agcThresholdExpectedDelta")] = 0;
        }

        if (stepDb == 0) {
            m[QStringLiteral("rfGainNotExercised")] = QStringLiteral(
                "the published gain range %1..%2 dB leaves no room for a probe "
                "step from %3 dB").arg(low).arg(high).arg(startGain);
        } else if (echoed != target) {
            // THE ONE CONCERN THIS CHECK EARNS. The echo carries the value the
            // hardware clamped to, so its absence means the command did not
            // reach the backend at all — which is the claim the deleted
            // hardcoded assertion used to make without ever testing it.
            problems << QStringLiteral(
                "the RF Gain control did not reach the backend: asked for %1 dB "
                "and the pan reports %2 dB. This route echoes the value the "
                "hardware took, so a missing echo means the command went nowhere")
                .arg(target).arg(echoed);
        } else if (!haveLevels) {
            problems << QStringLiteral(
                "no S-meter reading either side of the RF gain step — the gain "
                "reached the backend but its effect could not be measured");
        }
        // Reported whether or not the levels came back: this one does not
        // depend on a meter, so a quiet band cannot excuse it.
        if (agcSlice && stepDb != 0 && agcTAfter != agcTBefore) {
            problems << QStringLiteral(
                "an RF gain step of %1 dB moved the operator's AGC threshold "
                "from %2 to %3. The gain is compensated below the slider, in "
                "the derived WDSP ceiling — moving the operator's own setpoint "
                "makes it walk every time the gain changes")
                .arg(stepDb).arg(agcTBefore).arg(agcTAfter);
        }
    }

    record(QStringLiteral("control-effect"),
           QStringLiteral("Controls are certified by their effect, not readback"),
           m,
           QStringLiteral(
               "Halving a linear gain is -6.02 dB. That is arithmetic rather than "
               "a property of this radio, which is what makes it a threshold that "
               "transfers to hardware nobody has characterised yet. The RF gain "
               "check is the same idea against a different invariant: the display "
               "reference tracks the commanded gain, so the S-meter must not move "
               "at all, and the amount it moves if the register was never written "
               "is known exactly."),
           problems.join(QStringLiteral("; ")),
           QStringLiteral("control effects"));
}

namespace {

// Sampling cadence for the control stages: fine enough to time a confirmation
// read (~60 ms behind the write on Icom), coarse enough to stay cheap.
constexpr int kControlSampleMs = 100;
// Per probed value: the write, its confirmation read, and the model update.
constexpr int kControlProbeMs = 1200;
// The ends of a range hold this long instead: two IC-7300MK2 controls polls
// (3 s each), so a periodic re-read that re-asserts a wrong value is inside the
// window. The on-at-0 squelch defect was re-asserted that way (#6175).
constexpr int kBoundaryHoldMs = 6500;
// Per front-end transition: longer than one 3 s poll, so a coupled control the
// radio changed without reporting converges inside the window and is timed.
constexpr int kInterlockWatchMs = 4000;

QJsonValue msOrNull(int index)
{
    return index < 0 ? QJsonValue() : QJsonValue((index + 1) * kControlSampleMs);
}

}  // namespace

// While SQL is off, Icom retains the manual threshold in the RX applet.
// Reapply it as a manual choice before turning SQL off so later radio echoes
// and reconnects use the operator's threshold.
static void restoreProbedSquelch(QPointer<SliceModel> slice, bool on, int level, int manual)
{
    if (!slice) { return; }
    if (!on && slice->manualSquelchLevel() != manual) {
        slice->setManualSquelch(true, manual);
    }
    if (slice) {
        slice->setSquelch(on, level);
        if (slice) { slice->setManualSquelchLevel(manual); }
    }
}

void RadioCertification::stageControlDomain(const Options& o)
{
    // A SCALED CONTROL READS BACK WHERE IT WAS WRITTEN, ACROSS ITS WHOLE RANGE.
    //
    // The IC-7300MK2 wrote PROC as NOR/DX/DX+ and decoded the confirmation read
    // as a percent, so NOR and DX snapped to DX+ (#6171, fixed by #6174). Its
    // squelch, with no enable register, read its own "on at 0" write back as Off
    // and stuck there (#6172, fixed by #6175). Both backends had round-trip
    // tests that shared the wrong convention. So each published value is
    // written through the operator's setter and the model is watched until the
    // radio has answered — and, at the ends of the range, through two polls.
    //
    // A model that never reads back also holds. This proves no contradicting
    // readback arrived, not that one did; persist's restart read is the
    // independent half.
    if (!m_radio)
        return;
    const RadioCapabilities caps = m_radio->backendCapabilities();
    QStringList problems;
    QJsonObject m;
    bool interrupted = false;

    // spin() runs the event loop, where a disconnect deletes slices and can
    // delete the radio model; `alive` is re-asked after every wait.
    auto sweep = [&](const QString& name, int maximum,
                     const std::function<bool()>& alive,
                     const std::function<void(int)>& write,
                     const std::function<int()>& read) {
        QJsonArray rows;
        QJsonArray failed;
        const std::vector<int> values = certmath::domainProbeValues(maximum);
        for (int value : values) {
            if (!alive()) {
                interrupted = true;
                break;
            }
            const bool end = value == values.front() || value == values.back();
            write(value);
            std::vector<int> samples;
            for (int t = 0; t < (end ? kBoundaryHoldMs : kControlProbeMs); t += kControlSampleMs) {
                spin(kControlSampleMs);
                if (!alive())
                    break;
                samples.push_back(read());
            }
            if (!alive() || samples.empty()) {
                interrupted = true;
                break;
            }
            const certmath::Readback r = certmath::readbackOf(samples, value);
            const int landed = r.departedAt >= 0 ? samples[static_cast<std::size_t>(r.departedAt)]
                                                 : samples.back();
            rows.append(QJsonObject{
                {QStringLiteral("written"), value},
                {QStringLiteral("heldMs"), end ? kBoundaryHoldMs : kControlProbeMs},
                {QStringLiteral("agreedAtMs"), msOrNull(r.agreedAt)},
                {QStringLiteral("departedAtMs"), msOrNull(r.departedAt)},
                {QStringLiteral("landedAt"), landed},
                {QStringLiteral("held"), r.held()},
            });
            if (!r.held()) {
                failed.append(value);
                problems << (r.agreedAt < 0
                    ? QStringLiteral("%1 %2 was never read back as written: the model "
                                     "sat at %3")
                          .arg(name).arg(value).arg(landed)
                    : QStringLiteral("%1 %2 read back as written, then moved to %3 "
                                     "after %4 ms")
                          .arg(name).arg(value).arg(landed)
                          .arg((r.departedAt + 1) * kControlSampleMs));
            }
        }
        return QJsonObject{
            {QStringLiteral("maximum"), maximum},
            {QStringLiteral("probes"), rows},
            {QStringLiteral("notHeld"), failed},
        };
    };

    // ---- speech processor level: written only while PROC is on (Icom 14 0E) ----
    const RadioControlSession processorSession = m_radio->controlSession();
    const auto sameSession = [this, radio = m_radio, processorSession] {
        return radio && m_radio == radio && radio->controlSessionCurrent(processorSession);
    };
    if (caps.speechProcessorControl && sameSession()) {
        auto& tx = m_radio->transmitModel();
        const bool enableWas = tx.speechProcessorEnable();
        const int levelWas = tx.speechProcessorLevel();
        // Restore before keyed stages only while the original session is live.
        // A dropped link may leave the radio at the probe level. Even on a
        // reconnect to the same radio, the old sweep cannot overwrite new settings.
        const auto restore = qScopeGuard([&] {
            if (!sameSession()) { return; }
            m_radio->transmitModel().setSpeechProcessorLevel(levelWas);
            spin(400);
            if (!enableWas && sameSession()) {
                m_radio->transmitModel().setSpeechProcessorEnable(false);
            }
        });
        if (!enableWas) {
            tx.setSpeechProcessorEnable(true);
            spin(400);
        }
        QJsonObject proc = sweep(caps.speechProcessorControl->label,
                                 caps.speechProcessorControl->levelMaximum, sameSession,
                                 [this](int v) { m_radio->transmitModel().setSpeechProcessorLevel(v); },
                                 [this] { return m_radio->transmitModel().speechProcessorLevel(); });
        proc[QStringLiteral("enabledForSweep")] = !enableWas;
        m[QStringLiteral("speechProcessorLevel")] = proc;
    } else {
        m[QStringLiteral("speechProcessorLevel")] = QStringLiteral(
            "not exercised: no backend applies a speech processor level");
    }

    // ---- squelch: the sample carries the enable, -1 for Off ----
    //
    // A level-only comparison reads "on at 0" back as 0 and certifies the
    // defect. Auto SQL writes the slice on every pan frame, so with it engaged
    // a "moved to N" here would be Auto, not a decode: decline instead.
    std::optional<bool> autoBefore;
    if (o.autoSquelchEngaged)
        autoBefore = o.autoSquelchEngaged();
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (autoBefore.value_or(false)) {
        m[QStringLiteral("squelch")] = QStringLiteral(
            "not exercised: Auto SQL is engaged and would overwrite every probe");
    } else if (slice) {
        const bool onWas = slice->squelchOn();
        const int levelWas = slice->squelchLevel();
        const int manualWas = slice->manualSquelchLevel();
        const auto restore = qScopeGuard([&] {
            if (!slice || diagnosticSlice() != slice.data()) { return; }
            restoreProbedSquelch(slice, onWas, levelWas, manualWas);
            spin(600);
        });
        QJsonObject sql = sweep(QStringLiteral("squelch"), 100,
                                [this, slice] { return slice && diagnosticSlice() == slice.data(); },
                                [slice](int v) { slice->setManualSquelch(true, v); },
                                [slice] { return slice->squelchOn() ? slice->squelchLevel() : -1; });
        sql[QStringLiteral("sampleEncoding")] = QStringLiteral("level while on, -1 while off");
        const std::optional<bool> autoAfter = o.autoSquelchEngaged ? o.autoSquelchEngaged()
                                                                   : std::nullopt;
        sql[QStringLiteral("autoSquelchEngaged")] =
            autoBefore ? QJsonValue(*autoBefore) : QJsonValue();
        if (autoAfter.value_or(false)) {
            // Engaged during the sweep: its departures may be Auto's writes.
            problems << QStringLiteral("INCONCLUSIVE — Auto SQL was engaged during the "
                                       "squelch sweep, so its departures may be Auto's");
        } else if (!autoBefore) {
            sql[QStringLiteral("autoSquelchNote")] = QStringLiteral(
                "Auto SQL state not observable from this run; a departure that lands "
                "on the same level for every probe may be Auto rather than a decode");
        }
        m[QStringLiteral("squelch")] = sql;
    }

    if (interrupted) {
        problems.prepend(QStringLiteral("INCONCLUSIVE — the radio, slice or link went "
                                        "away mid-sweep"));
    }
    record(QStringLiteral("control-domain"),
           QStringLiteral("A scaled control reads back where it was written"),
           m,
           QStringLiteral(
               "Every published value is written through the operator's setter "
               "and watched until the radio answers; both ends of the range are "
               "held through two periodic polls. A value that reads back "
               "elsewhere is decoded in a different domain from the one it was "
               "written in, and the next write is built from it."),
           problems.join(QStringLiteral("; ")),
           QStringLiteral("control domain"));
}

void RadioCertification::stageFrontEndInterlock()
{
    // A CONTROL THE RADIO CHANGES ON ITS OWN SHOWS AT ONCE.
    //
    // The IC-7300MK2 links its preamp and attenuator: ATT on drops the preamp,
    // preamp on drops ATT, ATT off restores the preamp — and reports none of
    // it. The other button learned it at the next 3 s poll (#6178, fixed by
    // #6183). So each transition below times when the control NOT written
    // reached its final value. One transition can be lucky with the poll
    // phase, so there are several.
    if (!m_radio)
        return;
    const QString panId = m_radio->panId();
    PanadapterModel* pan = panId.isEmpty() ? nullptr : m_radio->panadapter(panId);
    if (!pan || pan->preampLabels().size() < 2 || pan->attenuatorLabels().size() < 2) {
        record(QStringLiteral("front-end-interlock"),
               QStringLiteral("Coupled front-end controls show what the radio did"),
               QJsonObject{{QStringLiteral("exercised"), false},
                           {QStringLiteral("reason"), QStringLiteral(
                                "the pan publishes no stepped preamp and attenuator pair")}},
               QStringLiteral("Nothing to couple."), QString(),
               QStringLiteral("front-end interlock"));
        return;
    }

    const int preampWas = pan->preampStep();
    const int attWas = pan->attenuatorStep();
    const QPointer<PanadapterModel> watched(pan);
    // Every write follows an event-loop wait, so the radio or its pan can be
    // gone by then (disconnect, teardown): never write through either.
    auto write = [&](bool preamp, int step) {
        if (!m_radio || !watched)
            return;
        if (preamp)
            m_radio->setPanPreampFor(panId, step);
        else
            m_radio->setPanAttenuatorFor(panId, step);
    };

    // Start from both stages off, so every transition below has a known
    // interlock to expect.
    write(false, 0);
    spin(800);
    write(true, 0);
    spin(1500);

    struct Transition { bool preamp; int step; };
    const Transition transitions[] = {{true, 1}, {false, 1}, {false, 0}, {false, 1}, {true, 1}};
    QJsonArray rows;
    QStringList problems;
    int coupledChanges = 0;
    for (const Transition& t : transitions) {
        if (!watched)
            break;
        const int otherBefore = t.preamp ? watched->attenuatorStep() : watched->preampStep();
        write(t.preamp, t.step);
        std::vector<certmath::TimedSample> own;
        std::vector<certmath::TimedSample> other;
        for (int ms = kControlSampleMs; ms <= kInterlockWatchMs && watched; ms += kControlSampleMs) {
            spin(kControlSampleMs);
            if (!m_radio || !watched)
                break;
            own.push_back({ms, t.preamp ? watched->preampStep() : watched->attenuatorStep()});
            other.push_back({ms, t.preamp ? watched->attenuatorStep() : watched->preampStep()});
        }
        if (own.empty())
            break;
        const int otherAfter = other.back().value;
        const bool coupled = otherAfter != otherBefore;
        const int otherSettled = certmath::settledAtMs(other);
        const QString written = t.preamp ? QStringLiteral("preamp") : QStringLiteral("attenuator");
        const QString coupledName = t.preamp ? QStringLiteral("attenuator") : QStringLiteral("preamp");
        rows.append(QJsonObject{
            {QStringLiteral("wrote"), written},
            {QStringLiteral("step"), t.step},
            {QStringLiteral("ownStep"), own.back().value},
            {QStringLiteral("ownSettledMs"), certmath::settledAtMs(own)},
            {QStringLiteral("coupled"), coupledName},
            {QStringLiteral("coupledBefore"), otherBefore},
            {QStringLiteral("coupledAfter"), otherAfter},
            {QStringLiteral("coupledSettledMs"), coupled ? QJsonValue(otherSettled) : QJsonValue()},
        });
        if (own.back().value != t.step) {
            problems << QStringLiteral("%1 step %2 was written and the pan shows %3")
                            .arg(written).arg(t.step).arg(own.back().value);
        }
        if (coupled) {
            ++coupledChanges;
            if (otherSettled > certmath::kCoupledSettleBudgetMs) {
                problems << QStringLiteral(
                    "writing %1 %2 moved the %3 from %4 to %5 on the radio, and the "
                    "pan showed it after %6 ms (budget %7 ms). Inspect the CI-V "
                    "transaction trace to identify the delayed readback.")
                    .arg(written).arg(t.step).arg(coupledName).arg(otherBefore)
                    .arg(otherAfter).arg(otherSettled).arg(certmath::kCoupledSettleBudgetMs);
            }
        }
    }

    // Back where we found it. A stage that is on refuses the other, so restore
    // the one that must end up on last.
    if (attWas > 0) {
        write(true, preampWas);
        spin(800);
        write(false, attWas);
    } else {
        write(false, attWas);
        spin(800);
        write(true, preampWas);
    }
    spin(1500);
    const bool restored = watched && watched->preampStep() == preampWas
                       && watched->attenuatorStep() == attWas;
    if (!watched) {
        // A dropped link, not a refused restore: say which.
        problems.prepend(QStringLiteral("INCONCLUSIVE — the panadapter went away mid-stage; "
                                        "the front end was not restored"));
    } else if (!restored) {
        problems << QStringLiteral("could not restore the front end to preamp %1 / "
                                   "attenuator %2").arg(preampWas).arg(attWas);
    }

    record(QStringLiteral("front-end-interlock"),
           QStringLiteral("Coupled front-end controls show what the radio did"),
           QJsonObject{
               {QStringLiteral("exercised"), true},
               {QStringLiteral("budgetMs"), certmath::kCoupledSettleBudgetMs},
               {QStringLiteral("watchMs"), kInterlockWatchMs},
               {QStringLiteral("transitions"), rows},
               {QStringLiteral("coupledChanges"), coupledChanges},
               {QStringLiteral("restored"), restored},
           },
           QStringLiteral(
               "Each front-end write is watched for 4 s. Where the radio moved the "
               "other stage, the time it showed on the pan says whether the backend "
               "read it after the write or waited for a poll. No coupled change at "
               "all is reported, not judged: not every radio interlocks."),
           problems.join(QStringLiteral("; ")),
           QStringLiteral("front-end interlock"));
}

void RadioCertification::stageSquelchScale(const Options& o)
{
    // THE SQL LINE IS DRAWN WHERE THE RADIO'S GATE CLOSES.
    //
    // The line is the published SquelchLevelScale on the pan's dBm axis. The
    // Icom backend published Flex's -160 + level while the IC-7300MK2 gates at
    // about -195 + 1.5·level on its pan, so the line missed by up to 10 dB at
    // the levels squelch is used at (#6180, fixed by #6184). Nothing in the
    // client can see that: the line and Auto SQL both read the same record. So
    // the gate is found by its effect — the audio stops — against a steady
    // carrier whose pan peak is read off the bins the line is drawn on.
    if (!m_radio)
        return;
    // Guarded: every wait below runs the event loop, where a disconnect deletes
    // slices and pans.
    const QPointer<SliceModel> slice(diagnosticSlice());
    const QString panId = m_radio->panId();
    const QPointer<PanadapterModel> pan(panId.isEmpty() ? nullptr : m_radio->panadapter(panId));
    const std::optional<SquelchLevelScale> scale = m_radio->backendCapabilities().squelchLevelScale;
    const QString id = QStringLiteral("squelch-scale");
    const QString title = QStringLiteral("The SQL line sits where the radio's gate closes");
    const QString ref = QStringLiteral("squelch scale");
    if (!slice || !pan) {
        record(id, title, {}, QStringLiteral("No slice or pan to measure on."),
               QStringLiteral("no slice or panadapter"), ref);
        return;
    }
    if (!scale) {
        record(id, title, QJsonObject{{QStringLiteral("published"), false}},
               QStringLiteral("No scale is published, so no SQL line is drawn and "
                              "Auto SQL is withheld. Nothing to check."),
               QString(), ref);
        return;
    }
    QString mode;
    for (const QString& candidate : {QStringLiteral("USB"), QStringLiteral("LSB"),
                                     QStringLiteral("AM"), QStringLiteral("CW")}) {
        if (scale->appliesTo(candidate)) {
            mode = candidate;
            break;
        }
    }
    if (mode.isEmpty()) {
        record(id, title, QJsonObject{{QStringLiteral("modes"), QJsonArray::fromStringList(scale->modes)}},
               QStringLiteral("The scale covers none of USB/LSB/AM/CW."), QString(), ref);
        return;
    }
    // Auto SQL rewrites the slice's level on every pan frame, so a gate search
    // under it measures Auto, not the radio.
    const std::optional<bool> autoEngaged = o.autoSquelchEngaged ? o.autoSquelchEngaged()
                                                                 : std::nullopt;
    if (autoEngaged.value_or(false)) {
        record(id, title, QJsonObject{{QStringLiteral("autoSquelchEngaged"), true}},
               QStringLiteral("Auto SQL is engaged on the slice under test."),
               QStringLiteral("INCONCLUSIVE — Auto SQL is engaged and would overwrite "
                              "every probe; turn it off and re-run"),
               ref);
        return;
    }

    const double carrierMhz = o.squelchCarrierMhz > 0.0 ? o.squelchCarrierMhz
                                                        : o.referenceCarrierMhz;
    const double freqWas = slice->frequency();
    const QString modeWas = slice->mode();
    const bool onWas = slice->squelchOn();
    const int levelWas = slice->squelchLevel();
    const int manualWas = slice->manualSquelchLevel();
    bool interrupted = false;
    const auto restore = qScopeGuard([&] {
        if (!slice || diagnosticSlice() != slice.data())
            return;
        restoreProbedSquelch(slice, onWas, levelWas, manualWas);
        setDiagnosticMode(modeWas);
        setDiagnosticFrequency(freqWas);
        spin(800);
    });

    // Pan peak near the carrier and the pan floor, median of every frame in
    // the window, read from the bins the SQL line is drawn against.
    auto readPan = [&](double targetHz, int ms) {
        std::vector<double> peaks;
        std::vector<double> floors;
        const QPointer<PanadapterModel> p(pan);
        if (!m_radio)
            return std::pair{std::nan(""), std::nan("")};
        const auto c = QObject::connect(m_radio, &RadioModel::panFeedSpectrumReady, m_radio,
            [&, p](quint32 streamId, const QVector<float>& bins, qint64) {
                if (!p || streamId != p->panStreamId() || bins.isEmpty())
                    return;
                const double bwHz = p->bandwidthMhz() * 1e6;
                const double lowHz = p->centerMhz() * 1e6 - bwHz / 2.0;
                const std::vector<float> v(bins.cbegin(), bins.cend());
                const double binHz = bwHz / static_cast<double>(v.size());
                peaks.push_back(certmath::panPeakNear(v, lowHz, lowHz + bwHz, targetHz,
                                                      std::max(500.0, 2.0 * binHz)));
                floors.push_back(certmath::median(std::vector<double>(v.cbegin(), v.cend())));
            });
        spin(ms);
        QObject::disconnect(c);
        return std::pair{certmath::median(peaks), certmath::median(floors)};
    };

    // RMS of the audio the operator hears.
    auto audioDb = [&](int ms) {
        double sum = 0.0;
        qint64 n = 0;
        if (!m_radio)
            return -999.0;
        const auto c = QObject::connect(m_radio, &RadioModel::rxDemodAudioReady, m_radio,
            [&](const PcmFrame& pcm) {
                for (const float s : pcm.samples()) {
                    sum += static_cast<double>(s) * s;
                    ++n;
                }
            });
        spin(ms);
        QObject::disconnect(c);
        return n > 0 ? db(std::sqrt(sum / static_cast<double>(n))) : -999.0;
    };

    QJsonArray probes;
    auto findGate = [&](double openDb) {
        auto closedAt = [&](int level) {
            if (!slice || diagnosticSlice() != slice.data()) {
                // Ends the search quickly; the result is discarded below.
                interrupted = true;
                return true;
            }
            // From a gate heard closed at 100: a squelch tail (1.5 s on WDSP's
            // amsq) outlasts the settle, so a probe after an open one would
            // still hear audio and the search would land high.
            double d = -999.0;
            const certmath::GateProbe p = certmath::probeFromClosedGate(
                level, 100, certmath::GateProbeTiming{},
                [&](int l) { if (slice && diagnosticSlice() == slice.data()) { slice->setSquelch(true, l); } },
                [&](int ms) { spin(ms); },
                [&](int ms) { d = audioDb(ms); return certmath::gateClosed(openDb, d); });
            probes.append(QJsonObject{{QStringLiteral("level"), level},
                                      {QStringLiteral("audioDb"), d},
                                      {QStringLiteral("closed"), p.closed},
                                      {QStringLiteral("fromClosed"), p.fromClosed}});
            return p.closed;
        };
        // From 1: a radio with no squelch enable cannot gate at threshold 0.
        int gate = certmath::lowestClosedLevel(1, 100, closedAt);
        // Confirm with a one-level bracket, not a repeat at the gate itself:
        // there the carrier sits on the threshold and the gate chatters
        // (measured on the MK2: closed, then open 6 dB down, at one level).
        // At 100 there is no level above, so only the level below can confirm.
        bool confirmed = gate >= 1;
        if (gate == 100)
            confirmed = !closedAt(99);
        else if (gate >= 1)
            confirmed = closedAt(gate + 1) && (gate == 1 || !closedAt(gate - 1));
        return std::pair{gate, confirmed};
    };

    const double offsetMhz = o.referenceOffsetHz / 1.0e6;
    const double dialMhz = mode == QLatin1String("LSB") ? carrierMhz + offsetMhz
                                                        : carrierMhz - offsetMhz;
    if (!setDiagnosticMode(mode) || !setDiagnosticFrequency(dialMhz)) { return; }
    slice->setSquelch(false, levelWas);
    spin(2500);
    const auto [peakDb, floorDb] = readPan(carrierMhz * 1e6, 2000);
    const QJsonObject levels = meterSnapshot();
    const double openDb = audioDb(1000);

    QJsonObject m{
        {QStringLiteral("published"), true},
        {QStringLiteral("offsetDb"), scale->offsetDb},
        {QStringLiteral("dbPerStep"), scale->dbPerStep},
        {QStringLiteral("autoSquelch"), scale->autoSquelch},
        {QStringLiteral("mode"), mode},
        {QStringLiteral("carrierMhz"), carrierMhz},
        {QStringLiteral("dialMhz"), dialMhz},
        {QStringLiteral("preamp"), pan ? QJsonValue(pan->preampStep()) : QJsonValue()},
        {QStringLiteral("attenuator"), pan ? QJsonValue(pan->attenuatorStep()) : QJsonValue()},
        {QStringLiteral("autoSquelchEngaged"), autoEngaged ? QJsonValue(*autoEngaged) : QJsonValue()},
        {QStringLiteral("carrierPanPeakDb"), std::isfinite(peakDb) ? QJsonValue(peakDb) : QJsonValue()},
        {QStringLiteral("panFloorDb"), std::isfinite(floorDb) ? QJsonValue(floorDb) : QJsonValue()},
        {QStringLiteral("sLevelDbm"), levels.value(QStringLiteral("sLevelDbm"))},
        {QStringLiteral("openAudioDb"), openDb},
        {QStringLiteral("toleranceDb"), certmath::kSquelchLineToleranceDb},
    };
    QStringList problems;
    QString inconclusive;
    const double sLevel = levels.value(QStringLiteral("sLevelDbm")).toDouble(-999.0);
    if (!std::isfinite(peakDb)) {
        inconclusive = QStringLiteral("no pan bins near the carrier — is it on the pan?");
    } else if (!std::isfinite(floorDb) || peakDb <= floorDb) {
        inconclusive = QStringLiteral("the reference peak does not rise above the pan floor; "
                                      "a steady carrier is needed to measure the SQL line");
    } else if (sLevel > certmath::kS9Dbm) {
        // Above S9 Flex's scale and the MK2's measured one miss the gate by
        // similar amounts, so a pass here would certify either.
        inconclusive = QStringLiteral("the carrier reads %1 dBm, above S9, where a "
                                      "wrong scale lands near the gate too — choose a "
                                      "weaker carrier or add attenuation")
                           .arg(sLevel, 0, 'f', 1);
    } else if (openDb < -90.0) {
        inconclusive = QStringLiteral("no audio with squelch open, so a closed gate "
                                      "cannot be told from silence");
    } else {
        const auto [gate, confirmed] = findGate(openDb);
        m[QStringLiteral("gateLevel")] = gate;
        m[QStringLiteral("gateConfirmed")] = confirmed;
        if (interrupted) {
            inconclusive = QStringLiteral("the slice went away mid-search");
        } else if (gate < 1) {
            inconclusive = QStringLiteral("the gate is still open at level 100 — the "
                                          "carrier is above the whole scale");
        } else {
            const double lineDb = scale->thresholdDb(gate);
            const double errorDb = lineDb - peakDb;
            m[QStringLiteral("lineAtGateDb")] = lineDb;
            m[QStringLiteral("lineMinusCarrierDb")] = errorDb;
            // The same error split at the S-meter, which reads the passband
            // power the gate measures. S - peak is the carrier (a large one
            // means it does not dominate its passband). line - S is NOT the
            // scale error alone: the line is drawn on the pan's axis, which can
            // read a tone above its power (the HL2 pan by 6.02 dB,
            // Hl2Spectrum::kToneGainDb), and the record does not publish that
            // gain, so it is reported as measured. No verdict reads it.
            if (sLevel > -999.0) {
                m[QStringLiteral("lineMinusSLevelDb")] = lineDb - sLevel;
                m[QStringLiteral("sLevelMinusCarrierDb")] = sLevel - peakDb;
            }
            if (!confirmed) {
                inconclusive = QStringLiteral("the gate at level %1 did not bracket (closed "
                                              "one above, open one below) — a fading "
                                              "carrier or a non-monotonic gate")
                                   .arg(gate);
            } else if (std::fabs(errorDb) > certmath::kSquelchLineToleranceDb) {
                problems << QStringLiteral(
                    "the radio's squelch closed on this carrier at level %1, where the "
                    "SQL line is drawn at %2 dB, but the carrier peaks at %3 dB on the "
                    "pan: the line is %4 dB %5 the gate")
                    .arg(gate).arg(lineDb, 0, 'f', 1).arg(peakDb, 0, 'f', 1)
                    .arg(std::fabs(errorDb), 0, 'f', 1)
                    .arg(errorDb > 0 ? QStringLiteral("above") : QStringLiteral("below"));
            }
        }
    }
    m[QStringLiteral("carrierProbes")] = probes;

    // AUTO SQL picks floor + margin (5..20 dB) on the pan. It can only hold a
    // margin if the radio gates band noise inside that window above the floor.
    if (scale->autoSquelch && inconclusive.isEmpty() && slice) {
        probes = QJsonArray{};
        const double noiseDialMhz = dialMhz + 0.010;   // carrier out of the passband
        if (!setDiagnosticFrequency(noiseDialMhz)) {
            record(id, title, m, QStringLiteral("Noise measurement interrupted."), interruption(), ref);
            return;
        }
        slice->setSquelch(false, levelWas);
        spin(2500);
        const double noiseFloorDb = readPan(noiseDialMhz * 1e6, 2000).second;
        const double noiseOpenDb = audioDb(1000);
        // The carrier branch's silence guard, for the same reason: a near-silent
        // passband "closes" at any level and would report a gate from nothing.
        const bool noiseAudible = noiseOpenDb >= -90.0;
        const auto [noiseGate, noiseConfirmed] = noiseAudible ? findGate(noiseOpenDb)
                                                              : std::pair{-1, false};
        QJsonObject a{
            {QStringLiteral("dialMhz"), noiseDialMhz},
            {QStringLiteral("panFloorDb"), std::isfinite(noiseFloorDb) ? QJsonValue(noiseFloorDb) : QJsonValue()},
            {QStringLiteral("openAudioDb"), noiseOpenDb},
            {QStringLiteral("noiseGateLevel"), noiseGate},
            {QStringLiteral("noiseGateConfirmed"), noiseConfirmed},
            {QStringLiteral("probes"), probes},
        };
        if (!noiseAudible) {
            a[QStringLiteral("inconclusive")] = QStringLiteral(
                "no band-noise audio with squelch open; the noise gate cannot be found");
        } else if (noiseGate >= 1 && noiseConfirmed && !interrupted
                   && std::isfinite(noiseFloorDb)) {
            const double aboveFloorDb = scale->thresholdDb(noiseGate) - noiseFloorDb;
            a[QStringLiteral("noiseGateAboveFloorDb")] = aboveFloorDb;
            if (aboveFloorDb > 20.0) {
                problems << QStringLiteral(
                    "Auto SQL is offered, but the radio gates band noise %1 dB above "
                    "the pan floor: at its widest 20 dB margin Auto leaves the noise "
                    "open").arg(aboveFloorDb, 0, 'f', 1);
            }
        }
        m[QStringLiteral("autoSquelchCheck")] = a;
    }
    if (!inconclusive.isEmpty())
        problems.prepend(QStringLiteral("INCONCLUSIVE — ") + inconclusive);

    record(id, title, m,
           QStringLiteral(
               "Binary-search the squelch level at which the audio from a steady "
               "carrier stops, each probe approached from a gate heard closed so a "
               "squelch tail cannot carry one probe into the next, then compare the published line at that level with "
               "the carrier's pan peak. Report the carrier's S-meter reading too: "
               "above S9 a correct record can still sit several dB off. "
               "lineMinusSLevelDb is the line less the S-meter, not the scale error: "
               "it includes any gain the pan gives a tone over its power (6.02 dB "
               "on the HL2). Only lineMinusCarrierDb is judged."),
           problems.join(QStringLiteral("; ")), ref);
}

void RadioCertification::stageMeterInventory()
{
    // Are the meters even connected? IRadioBackend::meterUpdate had NO consumer
    // anywhere for the whole receive bring-up, so every value this backend
    // computed was discarded and the S-meter was correct for days without ever
    // being visible. A meter that is defined but never updates looks identical
    // to a quiet band.
    if (!m_radio)
        return;
    const auto& meters = m_radio->meterModel();
    QJsonObject m;
    QStringList definedNeverFed, expectedButMissing, unitMismatches, inconclusive;
    QString swrConcern;
    bool swrInconclusive = false;
    const auto publication = currentSwrPublication();
    const std::optional<quint64> runClears = publication
        ? std::optional(publication->gateClears - m_swrBaseline->gateClears) : std::nullopt;

    // kMeterTable's `expectedOnHl2` column is a fact about ONE radio class.
    const bool tableAppliesToThisRadio =
        m_radio->family().compare(QStringLiteral("hl2"), Qt::CaseInsensitive) == 0;

    // DID THIS RUN ACTUALLY TRANSMIT? Established from forward power observed
    // inside a keyed window — a quantity independent of the meters being judged
    // — because with the operator's drive slider at zero every keyed stage
    // succeeded, keyRefusals was 0, every precondition passed, and the radio
    // radiated nothing. The report must not blame TX:SWR and recommend deleting
    // it.
    const bool rfConfirmed = keyedRfConfirmed();
    const bool anyKeyedWindow = m_keyedWindows > 0;
    // ASK THE MODEL, do not report the observation flag. m_fwdPowerMeterDefined
    // is only set when a keyed window actually looked, so on a run where every
    // key was refused it reads false — which states as a fact about the radio
    // ("it defines no forward-power meter") something that is really a fact
    // about the run ("nothing ever looked"). The distinction is the whole
    // subject of this stage.
    const bool fwdMeterDefined =
        meters.findMeter(QStringLiteral("TX"), QStringLiteral("FWDPWR")) >= 0;
    m[QStringLiteral("keyedRf")] = QJsonObject{
        {QStringLiteral("confirmed"), rfConfirmed},
        {QStringLiteral("keyedWindows"), m_keyedWindows},
        {QStringLiteral("freshForwardPowerSamples"), m_keyedRfSamples},
        {QStringLiteral("maxWattsWhileKeyed"),
         m_keyedRfSamples > 0 ? QJsonValue(m_keyedFwdWattsMax) : QJsonValue()},
        {QStringLiteral("floorWatts"), static_cast<double>(kKeyedRfFloorWatts)},
        {QStringLiteral("forwardPowerMeterDefined"), fwdMeterDefined},
        {QStringLiteral("keyRefusals"), m_keyRefusals},
        // The producer's own gate beside the consumer floor above, so a reader
        // can see WHY a derived meter stayed silent in a run that radiated
        // (#7063). Null where the backend declares no gate — which is not the
        // same as a gate that was cleared.
        {QStringLiteral("backendSwrGateCounts"),
         m_swrGateCounts >= 0 ? QJsonValue(m_swrGateCounts) : QJsonValue()},
        // THE FIELD THE VERDICT TURNS ON: keyed windows that passed every gate
        // the producer applies before publishing SWR. 0 explains a silent
        // meter; above 0 means a silent meter is a defect.
        {QStringLiteral("backendSwrGateClearsWhileKeyed"),
         m_swrGateClears >= 0 ? QJsonValue(m_swrGateClears) : QJsonValue()},
        // Reported for scale only — how far below the floor the run sat. No
        // verdict rests on it: a peak above the floor can still be withheld.
        {QStringLiteral("maxForwardCountsWhileKeyed"),
         m_keyedFwdCountsMax >= 0 ? QJsonValue(m_keyedFwdCountsMax) : QJsonValue()},
        {QStringLiteral("maxDrivePercentWhileKeyed"),
         m_keyedDrivePercentMax >= 0 ? QJsonValue(m_keyedDrivePercentMax) : QJsonValue()},
    };

    for (const MeterSpec& spec : kMeterTable) {
        const QString key = QString::fromLatin1(spec.source) + QLatin1Char(':')
                          + QString::fromLatin1(spec.name);
        const int idx = meters.findMeter(QString::fromLatin1(spec.source),
                                         QString::fromLatin1(spec.name));
        const qint64 age = idx >= 0 ? meters.valueAgeMs(idx) : -1;
        // `acceptedUnits` (from kMeterSurfaces) is every unit the consumer handles;
        // `declaredUnit` is what the backend published. A declaration outside the
        // set means the meter is already misread however fresh it is (e.g. FWDPWR in
        // W against a dBm consumer).
        const MeterDef* def = idx >= 0 ? meters.meterDef(idx) : nullptr;
        const QString declared = def ? def->unit : QString();
        const MeterSurface* surface = meterSurfaceFor(key);
        const QString accepted =
            surface ? QString::fromLatin1(surface->acceptedUnits) : QString();
        const bool unitDisagrees = def && surface
            && !meterUnitAccepted(accepted, declared);
        if (unitDisagrees)
            unitMismatches << QStringLiteral("%1 (declared %2, consumer handles %3)")
                                  .arg(key, declared, accepted);

        // INCONCLUSIVE, not "never fed". A meter cannot be judged by a run that
        // never produced the thing it measures, and NOT-TESTED is a first-class
        // outcome. Two rungs: a key
        // that never went down leaves even the host-side transmit meters
        // unexercised; a key that went down silently additionally leaves the RF
        // ones unexercised.
        QString untestedBecause;
        if (spec.needsKey && !anyKeyedWindow) {
            untestedBecause = m_sliceRun && !m_sliceRun->refusedBecause.isEmpty()
                ? m_sliceRun->refusedBecause : m_keyRefusals > 0
                ? QStringLiteral("the radio refused every key this run (%1 refusals), "
                                 "so nothing was ever transmitted for this meter to "
                                 "measure").arg(m_keyRefusals)
                : QStringLiteral("no stage in this run keyed the transmitter, so "
                                 "nothing was ever transmitted for this meter to "
                                 "measure");
        } else if (spec.needsForwardPower && !rfConfirmed) {
            untestedBecause = QStringLiteral(
                "no keyed stage in this run produced forward power above %1 W, so "
                "this meter had nothing to report")
                .arg(static_cast<double>(kKeyedRfFloorWatts), 0, 'g', 3);
        } else if (spec.gatedOnForwardCounts && m_swrGateCounts > 0
                   && (runClears ? *runClears == 0 : m_swrGateClears == 0)) {
            // THE RUN RADIATED, AND THE PRODUCER STILL WITHHELD THIS METER.
            // rfConfirmed is true here: the keyed-RF precondition is satisfied
            // at MeterModel's consumer floor, which on the HL2 is ~67x below
            // the counts gate the backend applies before it publishes SWR at
            // all. Reporting "never fed" in that band condemns a meter that is
            // working exactly as designed (#7063): when a meter is gated on
            // another meter, a suppressed reading must name its gate rather
            // than reporting as merely stale.
            //
            // == 0, NOT "the peak was below the gate". The producer counts the
            // windows its own suppression decision let through, so 0 is a fact
            // about every window of the over rather than an inference from the
            // peak. Above 0 is equally conclusive the other way, which is why
            // this branch declines then and lets the real-defect verdict stand.
            // A peak at or above the floor with 0 passes means the key-on and
            // speech-pause gate withheld every window, which drive cannot fix.
            //
            // Full drive leaves stimulus strength unknown. Detector health
            // needs an independent forward-power measurement at any drive.
            const bool atFullDrive = m_keyedDrivePercentMax >= 100;
            const bool peakReachedFloor = m_keyedFwdCountsMax >= m_swrGateCounts;
            untestedBecause = peakReachedFloor
                ? QStringLiteral(
                      "the backend suppressed this meter: it publishes it only on "
                      "keyed windows that reach %1 forward counts and pass its "
                      "key-on and speech-pause gate. The sampled window peak "
                      "reached %2, but no keyed window in this run passed that "
                      "gate. That is the backend working as designed, not a dead "
                      "meter: the first windows of every over are withheld, so key "
                      "a steady carrier for longer to exercise it")
                      .arg(m_swrGateCounts)
                      .arg(m_keyedFwdCountsMax)
                : QStringLiteral(
                "the backend suppressed this meter: it publishes it only above "
                "%1 forward counts, and no keyed window in this run reached "
                "that floor (the sampled window peak reached %2). %3")
                .arg(m_swrGateCounts)
                .arg(m_keyedFwdCountsMax)
                .arg(atFullDrive
                     ? QStringLiteral(
                           "DRIVE WAS ALREADY AT 100%; a quiet stimulus can still "
                           "leave the forward reading below the gate. Check the "
                           "selected tone level and independently measured forward power "
                           "before concluding anything about the detector or its "
                           "scaling; this tool raises neither stimulus nor drive by itself")
                     : QStringLiteral(
                           "That is the backend working as designed, not a dead "
                           "meter — raise drive (this run keyed at %1%) until "
                           "the forward reading clears the gate to exercise it")
                       .arg(m_keyedDrivePercentMax));
        }

        QJsonObject row{
            {QStringLiteral("acceptedUnits"), accepted},
            {QStringLiteral("declaredUnit"), declared},
            {QStringLiteral("unitDisagrees"), unitDisagrees},
            {QStringLiteral("defined"), idx >= 0},
            {QStringLiteral("everFed"), age >= 0},
            {QStringLiteral("ageMs"), static_cast<double>(age)},
            {QStringLiteral("needsKey"), spec.needsKey},
            {QStringLiteral("needsForwardPower"), spec.needsForwardPower},
            // Named for the radio class it describes, not "this radio" — the
            // old key claimed the table had been evaluated against whatever
            // backend happened to be connected.
            {QStringLiteral("expectedOnHl2Class"), spec.expectedOnHl2},
            // fromUtf8, not fromLatin1: these notes are UTF-8 source literals
            // and Latin-1 decoding mangled the one em dash in the table into
            // three characters in the report.
            {QStringLiteral("note"), QString::fromUtf8(spec.note)},
        };
        // `|| !publication`: a link drop or a backend replacement withdraws the
        // meter definitions, so "not defined" after a session change is the
        // change, not a fact about the radio. It stays INCONCLUSIVE.
        if (spec.gatedOnForwardCounts && m_swrBaseline && (idx >= 0 || !publication)) {
            row[QStringLiteral("fedWhileKeyedThisRun")] = publication
                ? QJsonValue(m_keyedSwrReceived) : QJsonValue();
            row[QStringLiteral("gateClearsThisRun")] = publication
                ? QJsonValue(static_cast<qint64>(*runClears)) : QJsonValue();
            if (!publication) {
                swrConcern = QStringLiteral("the SWR publication session changed during the run");
            } else if (anyKeyedWindow && *runClears > 0 && !m_keyedSwrReceived) {
                row[QStringLiteral("verdict")] = QStringLiteral("NOT DELIVERED");
                swrConcern = QStringLiteral("%1 keyed window(s) cleared the SWR gate, but no keyed "
                                            "SWR reading reached the meter during this run").arg(*runClears);
            } else if (!m_keyedSwrReceived) {
                if (anyKeyedWindow && publication->forwardWindows == m_swrBaseline->forwardWindows) {
                    swrConcern = QStringLiteral("no keyed forward sample was available during this run");
                } else if (!untestedBecause.isEmpty()) {
                    swrConcern = untestedBecause;
                } else {
                    swrConcern = QStringLiteral("no keyed window cleared the SWR gate during this run");
                }
            }
            if (!swrConcern.isEmpty()) {
                if (!row.contains(QStringLiteral("verdict"))) {
                    row[QStringLiteral("verdict")] = QStringLiteral("INCONCLUSIVE");
                    row[QStringLiteral("inconclusiveReason")] = swrConcern;
                    swrInconclusive = true;
                }
                row[QStringLiteral("reason")] = swrConcern;
                swrConcern = key + QStringLiteral(" — ") + row.value(QStringLiteral("verdict")).toString()
                    + QStringLiteral(": ") + swrConcern;
            }
            m[key] = row;
            continue;
        }
        const bool untested = !untestedBecause.isEmpty();
        if (untested && idx >= 0 && age < 0) {
            row[QStringLiteral("verdict")] = QStringLiteral("INCONCLUSIVE");
            row[QStringLiteral("inconclusiveReason")] = untestedBecause;
        }
        m[key] = row;

        // Defined but never fed renders as a real instrument reading nothing,
        // which is worse than an absent one: the operator has no way to tell it
        // apart from a quiet band.
        // By the time this runs, the stages above have keyed and injected
        // audio, so a meter with no value has genuinely never been fed rather
        // than merely not exercised — PROVIDED those stages transmitted. When
        // they did not, the silence says nothing about the meter and this is an
        // inconclusive result, not a negative one.
        if (idx >= 0 && age < 0) {
            if (untested)
                inconclusive << key;
            else
                definedNeverFed << key;
        }
        if (tableAppliesToThisRadio && spec.expectedOnHl2 && idx < 0)
            expectedButMissing << key;
    }
    m[QStringLiteral("expectationsApplied")] = tableAppliesToThisRadio;

    QString concern;
    if (!tableAppliesToThisRadio) {
        // THE EXPECTATIONS ARE ONE RADIO'S, so do not apply them to another and
        // present the result as a verdict. Run against a Flex, FWDPWR/REFPWR/ALC
        // are real published meters marked expected=false here, so the inventory
        // would have reported a clean bill of health for meters it never checked
        // for — a confident verdict derived from a different radio's
        // expectations, which is the exact shape of error this tool exists to
        // catch. The per-meter defined/everFed data below is measured and stays
        // valid on any backend.
        concern = QStringLiteral(
            "the expected-meter table is Hermes-Lite 2 specific and this radio "
            "reports family '%1', so no expectation was applied. The per-meter "
            "defined/everFed readings below are still measured and valid; add a "
            "family column to get an inventory verdict on this radio").arg(m_radio->family());
    } else if (!expectedButMissing.isEmpty()) {
        concern = QStringLiteral("expected on this radio but not defined: ")
                + expectedButMissing.join(QStringLiteral(", "));
    }
    // NOT DELIVERED is a negative finding and sits with the others.
    if (!swrConcern.isEmpty() && !swrInconclusive) {
        if (!concern.isEmpty()) { concern += QStringLiteral(". "); }
        concern += swrConcern;
    }
    if (!definedNeverFed.isEmpty()) {
        if (!concern.isEmpty()) concern += QStringLiteral(". ");
        concern += QStringLiteral(
            "DEFINED BUT NEVER FED — these render as instruments reading a quiet "
            "band and cannot be told apart from one: ")
            + definedNeverFed.join(QStringLiteral(", "))
            + QStringLiteral(". Either publish them with a documented scale or "
                             "stop defining them");
    }
    // INCONCLUSIVE COMES BEFORE THE NEGATIVE FINDINGS, and is worded as a
    // statement about the RUN rather than about the meters. A reader who skims
    // must not come away with "TX:SWR is broken" from a run that never keyed
    // the PA, because the remedy the negative form recommends is deleting a
    // working meter.
    // The gated row's own INCONCLUSIVE sentence follows the same rule; the
    // lead below, when there is one, still goes first.
    if (swrInconclusive) {
        concern = concern.isEmpty() ? swrConcern : swrConcern + QStringLiteral(". ") + concern;
    }
    if (!inconclusive.isEmpty()) {
        QString why;
        const bool keyedStagesSkipped = !anyKeyedWindow && !m_keyedSkipReason.isEmpty();
        if (keyedStagesSkipped) {
            why = QStringLiteral("the keyed meter checks were skipped because %1")
                      .arg(m_keyedSkipReason);
        } else if (!anyKeyedWindow && m_sliceRun && !m_sliceRun->refusedBecause.isEmpty()) {
            why = m_sliceRun->refusedBecause;
        } else if (m_keyRefusals > 0 && !anyKeyedWindow) {
            // A refused action reads as a broken subject. Name the refusal,
            // because it is the actionable fact and the meters are not the
            // subject of it.
            why = QStringLiteral(
                "the radio refused every key this run (%1 refusals) — enable TX "
                "automation, or check band limits and interlocks")
                .arg(m_keyRefusals);
        } else if (!anyKeyedWindow) {
            why = QStringLiteral("no stage in this run keyed the transmitter");
        } else if (!fwdMeterDefined) {
            why = QStringLiteral(
                "this radio defines no TX:FWDPWR meter, so there is no quantity "
                "independent of the meters below that can confirm a transmission");
        } else if (m_keyedRfSamples == 0) {
            why = QStringLiteral(
                "forward power was never fresh inside a keyed window across %1 "
                "keyed stage(s)").arg(m_keyedWindows);
        } else if (rfConfirmed) {
            // THE RUN RADIATED. Every branch above describes a run that did not,
            // and so does the lead below, so a gated meter reaching this list
            // needs its own sentence — otherwise the stage asserts "no confirmed
            // RF" about a run whose forward power it just reported, and then
            // blames a slider, an interlock, a band limit and a dead PA, none of
            // which apply (#7063). The concern must not contradict its own
            // measurement.
            why = QStringLiteral(
                "the backend withheld them: this run DID produce RF (forward "
                "power peaked at %1 W across %2 keyed stage(s)), but a meter "
                "derived from the directional readings is published only above "
                "its own threshold, and this run stayed below it")
                .arg(m_keyedFwdWattsMax, 0, 'g', 3)
                .arg(m_keyedWindows);
        } else {
            why = QStringLiteral(
                "forward power peaked at %1 W across %2 keyed stage(s), below the "
                "%3 W floor an SWR reading needs behind it — the RF power slider "
                "at 0 does this, and so do an interlock, a band limit and a PA "
                "that never enabled")
                .arg(m_keyedFwdWattsMax, 0, 'g', 3)
                .arg(m_keyedWindows)
                .arg(static_cast<double>(kKeyedRfFloorWatts), 0, 'g', 3);
        }
        // The lead states WHY the run cannot judge these meters, and the two
        // reasons are different: the run never produced confirmed RF, or it did
        // and the producer withheld a derived meter anyway. Asserting the first
        // when the second is true states a fact about the run that the same
        // report contradicts two fields away (#7063).
        const QString lead = QStringLiteral("INCONCLUSIVE — %1, so nothing here "
                                            "is a verdict on these meters: ")
                .arg(rfConfirmed
                         ? QStringLiteral("this run produced RF but could not "
                                          "exercise every meter below")
                         : QStringLiteral("this run produced no confirmed RF"))
            + inconclusive.join(QStringLiteral(", "))
            + QStringLiteral(". ") + why
            + (keyedStagesSkipped
                   ? QString()
                   : QStringLiteral(". Re-run with drive up and into a load before "
                                    "concluding anything about them"));
        concern = concern.isEmpty() ? lead : lead + QStringLiteral(". ") + concern;
    }

    // A UNIT MISMATCH OUTRANKS EVERYTHING ELSE HERE, so it goes first. Every
    // other concern in this stage describes a meter that is not there; this one
    // describes a meter that IS there, is fresh, and is wrong — which is the
    // only failure mode in the set that looks healthy from every angle the
    // stage previously had.
    if (!unitMismatches.isEmpty()) {
        QString lead = QStringLiteral(
            "UNIT MISMATCH — these are defined, fed and MISREAD. The consumer "
            "converts by the unit it expects, not the one the backend declared: ")
            + unitMismatches.join(QStringLiteral(", "));
        concern = concern.isEmpty() ? lead : lead + QStringLiteral(". ") + concern;
    }

    // What the gauge will show, read through the converting consumers. Sampled
    // while keyed by stageMeterScale, behind each consumer's liveness gate;
    // unkeyed every TX quantity is absent and raw SWR reads its 1.0f
    // initialiser. The unkeyed reading is kept to show the gauge falls back
    // correctly.
    QJsonObject rendered = m_renderedWhileKeyed;
    const bool haveKeyedSample = !rendered.isEmpty();
    if (!haveKeyedSample)
        rendered = renderedSnapshot();
    rendered[QStringLiteral("sampledWhileKeyed")] = haveKeyedSample;
    m[QStringLiteral("asRendered")] = rendered;
    m[QStringLiteral("asRenderedUnkeyed")] = renderedSnapshot();

    record(QStringLiteral("meter-inventory"),
           QStringLiteral("Meters exist and actually receive values"),
           m,
           QStringLiteral(
               "Definition and delivery are separate wires and were connected "
               "separately. A defined meter that never updates is indistinguish"
               "able from a real reading of nothing — and from a meter that was "
               "never given anything to measure, which is why the RF-dependent "
               "rows are only judged once a keyed stage has been confirmed to "
               "produce forward power."),
           concern,
           QStringLiteral("orphaned meter seam"));
}

void RadioCertification::stageMeterScale(const Options& o)
{
    // SCALE, not just presence. A meter can be wired, fresh, and still wrong:
    // this radio published raw dBFS onto a dBm axis, and SWR once pegged at
    // 255.99:1 while idle because the ratio saturated the fixed-point range.
    //
    // Two checks with a KNOWN answer:
    //   - an injected test tone (-20 dBFS unless tone= says otherwise) must
    //     read about its own level on the mic peak meter
    //   - a dummy load must read about 1.0:1 on SWR
    // Neither is a guess about this radio; both are arithmetic.
    if (!m_audio || !m_radio)
        return;

    if (auto* tone = m_audio->clientTxTestTone()) {
        tone->setFrequencyHz(1000.0f);
        tone->setLevelDb(static_cast<float>(o.rfStimulusDbfs));
        tone->setEnabled(true);
    }
    const bool keyedOk = keyViaOperatorPath(true);
    spin(o.settleMs);
    const QJsonObject keyed = meterSnapshot();
    // SAMPLE THE CONSUMER HERE, WHILE THE KEY IS DOWN. This is the only moment
    // in the meters phase when a transmit-only quantity can exist, and the
    // inventory stage that reports it runs after stageControlEffect has unkeyed
    // and settled 700 ms — so it was reading the one instant the value is
    // guaranteed absent, and reported 0.001 W in a run that measured 2.0 W.
    if (keyedOk) {
        m_renderedWhileKeyed = renderedSnapshot();
        observeKeyedRf();
    }
    keyViaOperatorPath(false);
    if (auto* tone = m_audio->clientTxTestTone())
        tone->setEnabled(false);
    spin(900);

    const MeterScaleReading r = judgeMeterScale(keyedOk, keyed, o.rfStimulusDbfs);
    QJsonObject m{
        {QStringLiteral("injectedToneDbfs"), o.rfStimulusDbfs},
        {QStringLiteral("keyConfirmed"), keyedOk},
        {QStringLiteral("micPeakDbfs"), r.micPeakDbfs},
        {QStringLiteral("micPeakErrorDb"),
         r.micPeakDbfs.isDouble() ? QJsonValue(r.micPeakDbfs.toDouble() - o.rfStimulusDbfs)
                                  : QJsonValue()},
        {QStringLiteral("micPeakStale"), keyed.contains(QStringLiteral("micPeakDbfsStale"))},
        {QStringLiteral("swr"), r.swr},
        {QStringLiteral("swrStale"), keyed.contains(QStringLiteral("swrStale"))},
        // Whether RF happened, so a null swr can be told apart: no transmission
        // versus a meter that was not fed during one.
        {QStringLiteral("keyedRfConfirmed"), keyedRfConfirmed()},
        {QStringLiteral("maxFwdWattsWhileKeyed"),
         m_keyedRfSamples > 0 ? QJsonValue(m_keyedFwdWattsMax) : QJsonValue()},
    };
    if (!r.swrNote.isEmpty())
        m[QStringLiteral("swrNote")] = r.swrNote;

    record(QStringLiteral("meter-scale"),
           QStringLiteral("Meters read the right NUMBER, not just a number"),
           m,
           QStringLiteral(
               "Checks with a known answer: an injected tone should read its own "
               "level on the mic peak meter, and a dummy load should read near "
               "1.0:1. Absolute POWER is deliberately not checked — the counts "
               "are uncalibrated and presenting them as watts is the error this "
               "project already avoided once."),
           r.problems.join(QStringLiteral("; ")),
           QStringLiteral("SWR gating and the dB reference"));
}

RadioCertification::MeterScaleReading RadioCertification::judgeMeterScale(
    bool keyedOk, const QJsonObject& keyed, double toneDbfs)
{
    // Same freshness rule as stageRf and stageControlEffect: a stale value is
    // the last key's leftover, and a refused key measured nothing.
    MeterScaleReading r;
    if (!keyedOk) {
        r.swrNote = QStringLiteral("SWR not measurable: the key was refused");
        r.problems << QStringLiteral(
            "INCONCLUSIVE — the key was refused, so neither meter was read while "
            "transmitting");
        return r;
    }

    const bool haveMicPeak = keyed.contains(QStringLiteral("micPeakDbfs"))
                          && !keyed.contains(QStringLiteral("micPeakDbfsStale"));
    if (!haveMicPeak) {
        r.problems << QStringLiteral("no fresh mic peak reading while transmitting a tone");
    } else {
        const double micPeak = keyed.value(QStringLiteral("micPeakDbfs")).toDouble();
        r.micPeakDbfs = micPeak;
        if (std::fabs(micPeak - toneDbfs) > 3.0) {
            r.problems << QStringLiteral(
                "mic peak reads %1 dBFS for a %2 dBFS tone — a scale error of %3 dB")
                .arg(micPeak, 0, 'f', 1).arg(toneDbfs, 0, 'f', 1)
                .arg(micPeak - toneDbfs, 0, 'f', 1);
        }
    }

    const bool haveSwr = keyed.contains(QStringLiteral("swr"))
                      && !keyed.contains(QStringLiteral("swrStale"));
    if (!haveSwr) {
        r.swrNote = QStringLiteral(
            "SWR not measurable: the meter was not fed during this key");
        return r;
    }
    const double swr = keyed.value(QStringLiteral("swr")).toDouble();
    r.swr = swr;
    if (swr > 50.0) {
        r.problems << QStringLiteral(
            "SWR reads %1 into a load — a value that large usually means the "
            "ratio saturated its fixed-point range rather than a real mismatch")
            .arg(swr, 0, 'f', 1);
    }
    return r;
}

SliceModel* RadioCertification::diagnosticSlice() const
{
    if (!m_radio) { return nullptr; }
    SliceModel* slice = m_radio->slice(0);
    if (m_sliceRun && (!m_radio->controlSessionCurrent(m_sliceRun->session)
                       || slice != m_sliceRun->slice.data())) {
        return nullptr;
    }
    return slice;
}

bool RadioCertification::setDiagnosticFrequency(double mhz)
{
    SliceModel* slice = diagnosticSlice();
    if (!slice) { return false; }
    if (!m_sliceRun) {
        slice->setFrequency(mhz);
        return true;
    }
    if (m_sliceRun->frequencyChangedExternally) { return false; }
    if (m_sliceRun->receiveOnly && keyedDuringReceiveStage()) { return false; }
    m_sliceRun->requestedFrequency = mhz;
    if (!m_sliceRun->owns(mhz)) { m_sliceRun->ownedFrequencies.push_back(mhz); }
    const QScopedValueRollback writing(m_sliceRun->writingFrequency, true);
    slice->setFrequency(mhz);
    return diagnosticSlice() && !m_sliceRun->frequencyChangedExternally;
}

bool RadioCertification::digitalVoiceHeldElsewhere(const QString& mode) const
{
    // One slice at a time holds digital voice. Selecting it here would push
    // another receiver out of it, and this run must leave that one alone.
    const SliceModel* slice = diagnosticSlice();
    const int holder = DigitalVoiceModeRegistry::instance().activeSliceId();
    return slice && holder >= 0 && holder != slice->sliceId()
        && DigitalVoiceModeRegistry::modeForRadioMode(mode).has_value();
}

bool RadioCertification::setDiagnosticMode(const QString& mode)
{
    SliceModel* slice = diagnosticSlice();
    if (!slice || digitalVoiceHeldElsewhere(mode)) { return false; }
    if (!m_sliceRun) {
        slice->setMode(mode);
        return true;
    }
    if (m_sliceRun->modeChangedExternally) { return false; }
    if (m_sliceRun->receiveOnly && keyedDuringReceiveStage()) { return false; }
    m_sliceRun->requestedMode = mode;
    m_sliceRun->commandedMode = mode;
    m_sliceRun->modeConfirmed = !slice->receiveControlsConfirmed()
        && mode.compare(slice->mode(), Qt::CaseInsensitive) == 0;
    const QScopedValueRollback writing(m_sliceRun->writingMode, true);
    slice->setMode(mode);
    return diagnosticSlice() && !m_sliceRun->modeChangedExternally;
}

bool RadioCertification::waitForProbe(const QPointer<SliceModel>& slice,
                                      const std::function<bool()>& reported)
{
    const auto current = [&] {
        return slice && diagnosticSlice() == slice.data() && interruption().isEmpty();
    };
    const int budget = m_modeSettleMs >= 100 ? std::max(750, m_modeSettleMs) : m_modeSettleMs;
    QElapsedTimer timer;
    timer.start();
    if (budget == 0) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    while (current() && !reported() && timer.elapsed() < budget) {
        spin(std::clamp(budget - static_cast<int>(timer.elapsed()), 1, 50));
    }
    // A separate passband or squelch report can follow the mode.
    if (current() && reported() && m_modeSettleMs >= 50) {
        spin(50);
    }
    return current() && reported();
}

RadioCertification::ModeConfirmation RadioCertification::probeMode(const QString& mode, ModeProbe probe)
{
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice || !interruption().isEmpty()) { return {}; }
    const auto before = slice->receiveReportCounts();
    const bool measure = probe == ModeProbe::MeasurePassband;
    const bool squelch = probe == ModeProbe::MeasureSquelch;
    const bool elided = !slice->receiveControlsConfirmed() && slice->mode() == mode;
    if (probe == ModeProbe::Rewrite || ((measure || squelch) && elided)) {
        // SliceModel elides a same-mode command on optimistic backends.
        IRadioBackend* backend = m_radio->backend();
        if (!backend || slice->squelchAwaitingModeReport() || slice->receiveObservation().mode != mode) {
            return {};
        }
        backend->setSliceMode(slice->sliceId(), mode);
    } else if (elided) {
        return {!slice->squelchAwaitingModeReport() && slice->receiveObservation().mode == mode, false};
    } else if (!setDiagnosticMode(mode)) {
        return {};
    }
    const auto modeReported = [&] {
        return slice->receiveReportCounts().mode != before.mode && slice->receiveObservation().mode.has_value();
    };
    const bool settled = waitForProbe(slice, [&] {
        const auto reports = slice->receiveReportCounts();
        return modeReported() && (!measure || reports.freshPassbandSince(before))
            && (!squelch || reports.squelchOnForMode.has_value());
    });
    // A mode-only reply can still establish the mode and DATA even when
    // the IF read timed out. Never grade its cached edges or restore them.
    if (!slice || diagnosticSlice() != slice.data() || !interruption().isEmpty()) { return {}; }
    return {modeReported() && (!squelch || settled), measure && settled};
}

bool RadioCertification::probeFilter(int low, int high)
{
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice || !interruption().isEmpty()) { return false; }
    const auto before = slice->receiveReportCounts();
    slice->setFilterWidth(low, high);
    return waitForProbe(slice, [&] {
        const auto reports = slice->receiveReportCounts();
        const auto& rx = slice->receiveObservation();
        return reports.freshPassbandSince(before) && rx.filterLowHz && rx.filterHighHz;
    });
}

void RadioCertification::restoreDiagnosticSlice()
{
    const SliceRunState& state = *m_sliceRun;
    if (!state.slice && !state.requestedFrequency && !state.requestedMode) { return; }

    // An operator who keyed during the tune stages is on the air now. Put the
    // receiver back after that over, never under it.
    if (state.keyedWhileReceiving) {
        // A gap between CW characters is not the end of the over.
        int quietMs = 0;
        for (int waited = 0; waited < kOperatorOverWaitMs && quietMs < kOverEndedMs; waited += 100) {
            spin(100);
            quietMs = keyedNow() ? 0 : quietMs + 100;
        }
        if (quietMs < kOverEndedMs) {
            QString advice = QStringLiteral("The operator is still transmitting. Set the starting mode %1 and frequency %2 MHz by hand.")
                                 .arg(state.originalMode).arg(state.originalFrequency, 0, 'f', 6);
            if (state.filterRestore) {
                advice += QStringLiteral(" The %1 filter was %2..%3 Hz.").arg(state.filterRestore->mode)
                              .arg(state.filterRestore->lowHz).arg(state.filterRestore->highHz);
            }
            record(QStringLiteral("restore"), QStringLiteral("Restore slice frequency and mode"),
                   {{QStringLiteral("frequency"), QStringLiteral("skipped")},
                    {QStringLiteral("mode"), QStringLiteral("skipped")}},
                   QStringLiteral("Cleanup restores the controls still held by the diagnostic."), advice);
            return;
        }
    }

    QStringList reasons;
    QString frequency = QStringLiteral("unchanged");
    QString mode = QStringLiteral("unchanged");
    // Filters can be stored per mode, so this goes out before the mode does.
    if (SliceModel* slice = diagnosticSlice(); slice && state.keyedWhileReceiving && state.filterRestore) {
        const auto& filter = *state.filterRestore;
        if (!state.modeChangedExternally && slice->mode() == filter.mode
            && slice->userFilterEpoch() == filter.userFilterEpoch) {
            slice->setFilterWidth(filter.lowHz, filter.highHz);
        } else {
            reasons.append(QStringLiteral("The operator or radio changed the filter or mode. The %1 filter was %2..%3 Hz.")
                               .arg(filter.mode).arg(filter.lowHz).arg(filter.highHz));
        }
    }
    if (const SliceModel* slice = diagnosticSlice()) {
        if (state.requestedFrequency && state.frequencyChangedExternally) {
            frequency = QStringLiteral("skipped");
            reasons.append(QStringLiteral("The operator or radio changed frequency."));
        } else if (state.requestedFrequency && std::abs(slice->frequency() - state.originalFrequency) > 1e-6) {
            if (state.originalFrequency > 0.0 && state.owns(slice->frequency())) {
                frequency = setDiagnosticFrequency(state.originalFrequency)
                    ? QStringLiteral("restore requested") : QStringLiteral("skipped");
            } else {
                frequency = QStringLiteral("skipped");
                reasons.append(QStringLiteral("The diagnostic frequency could not be confirmed."));
            }
        }
    }
    if (const SliceModel* slice = diagnosticSlice()) {
        if (state.requestedMode && state.modeChangedExternally) {
            mode = QStringLiteral("skipped");
            reasons.append(QStringLiteral("The operator or radio changed mode."));
        } else if (state.requestedMode && slice->mode().compare(state.originalMode, Qt::CaseInsensitive) != 0) {
            if (digitalVoiceHeldElsewhere(state.originalMode)) {
                mode = QStringLiteral("skipped");
                reasons.append(QStringLiteral("Another slice is now in digital voice."));
            } else if (!state.originalMode.isEmpty() && slice->mode().compare(*state.requestedMode, Qt::CaseInsensitive) == 0) {
                mode = setDiagnosticMode(state.originalMode)
                    ? QStringLiteral("restore requested") : QStringLiteral("skipped");
            } else {
                mode = QStringLiteral("skipped");
                reasons.append(QStringLiteral("The diagnostic mode could not be confirmed."));
            }
        }
    } else {
        if (state.requestedFrequency && frequency != QLatin1String("restore requested")) { frequency = QStringLiteral("skipped"); }
        if (state.requestedMode) { mode = QStringLiteral("skipped"); }
        reasons.append(QStringLiteral("The original slice or radio session ended."));
    }

    record(QStringLiteral("restore"), QStringLiteral("Restore slice frequency and mode"),
           {{QStringLiteral("frequency"), frequency}, {QStringLiteral("mode"), mode}},
           QStringLiteral("Cleanup restores the controls still held by the diagnostic."),
           reasons.join(QLatin1Char(' ')));
}

void RadioCertification::stageTuning(const Options& o)
{
    // Control plane only — no DSP, no audio, no meters. If the radio is not
    // where it is said to be, nothing measured afterwards means anything, and
    // this is the cheapest thing to get wrong: the TX oscillator once sat on the
    // previous session's frequency while the VFO read the new one.
    if (!m_radio)
        return;
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice)
        return;

    // KEYED BY STEP INDEX, NOT BY FREQUENCY STRING. `radiocert tune 7.1` makes
    // the list {7.1, 8.1, 7.1, 3.7} and two steps collide on the key "7.1000",
    // so one measurement silently overwrites the other — a diagnostic quietly
    // reporting fewer results than it took.
    QJsonObject perFreq;
    int step = 0;
    for (const double mhz : {o.frequencyMhz, o.frequencyMhz + 1.0, 7.100, 3.700}) {
        if (!setDiagnosticFrequency(mhz)) { break; }
        spin(900);
        if (!slice || diagnosticSlice() != slice.data()) { break; }
        perFreq[QStringLiteral("step%1_%2MHz").arg(step++).arg(mhz, 0, 'f', 4)]
            = QJsonObject{
            {QStringLiteral("requestedMhz"), mhz},
            {QStringLiteral("readbackMhz"), slice->frequency()},
            {QStringLiteral("errorHz"), (slice->frequency() - mhz) * 1.0e6},
        };
    }
    if (setDiagnosticFrequency(o.frequencyMhz)) { spin(600); }

    QStringList bad;
    for (auto it = perFreq.begin(); it != perFreq.end(); ++it) {
        if (std::fabs(it.value().toObject().value(QStringLiteral("errorHz")).toDouble()) > 1.0)
            bad << it.key();
    }

    record(QStringLiteral("tuning"),
           QStringLiteral("The dial goes where it is told, across bands"),
           perFreq,
           QStringLiteral(
               "Several frequencies across bands, including ones far enough apart "
               "to force a DDC re-centre. Readback only proves the model agrees — "
               "a radio that reports no VFO cannot be asked where it really is."),
           bad.isEmpty() ? QString()
                         : QStringLiteral("these did not take: ") + bad.join(", "),
           QStringLiteral("connect-time state"));
}

void RadioCertification::stageModeMap()
{
    // A mode name the backend does not recognise can fall through to a default
    // silently, or a radio-side DATA flag can be dropped on readback and cleared
    // on the next write. Probe every mode the slice advertises in modeList()
    // first, followed by the canonical cross-radio probe matrix, and check
    // readback, passband geometry, idempotent rewrite, DATA separation, and
    // initial-state preservation.
    static const QStringList kCanonicalProbes{
        QStringLiteral("USB"),  QStringLiteral("LSB"),
        QStringLiteral("CW"),   QStringLiteral("CWU"),  QStringLiteral("CWL"),  QStringLiteral("CWR"),
        QStringLiteral("AM"),   QStringLiteral("SAM"),  QStringLiteral("DAM"),
        QStringLiteral("FM"),   QStringLiteral("NFM"),  QStringLiteral("DFM"),  QStringLiteral("WFM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL"),
        QStringLiteral("RTTY"), QStringLiteral("RTTYR"),
    };

    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice) {
        return;
    }

    auto same = [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) == 0;
    };
    auto listContains = [&](const QStringList& list, const QString& value) {
        for (const QString& item : list) {
            if (same(item, value)) {
                return true;
            }
        }
        return false;
    };

    const QStringList advertised = slice->modeList();
    QStringList probes;
    for (const QString& m : advertised) {
        if (!m.trimmed().isEmpty() && digitalVoiceModeSelectable(m) && !listContains(probes, m)) {
            probes << m;
        }
    }
    for (const QString& m : kCanonicalProbes) {
        if (!listContains(probes, m)) {
            probes << m;
        }
    }

    const QString restore = slice->mode();
    const std::optional<int> restoreHwData = slice->hardwareDataMode();
    // Unchanged modes can omit both the echo and the IF report. Start with
    // a real transition, without putting an unsupported alias ahead of the
    // only mode a receiver advertises.
    if (probes.size() > 1 && same(probes.front(), restore)
        && (advertised.isEmpty() || listContains(advertised, probes.at(1)))) {
        probes.swapItemsAt(0, 1);
    }

    QJsonObject results;
    QStringList retained;
    QStringList differed;
    QStringList badPassband;
    QStringList rewriteDrifted;
    QMap<QString, std::optional<int>> retainedHwData;
    QStringList unconfirmed;

    for (const QString& mode : probes) {
        if (!slice || diagnosticSlice() != slice.data() || !interruption().isEmpty()) { break; }
        const bool isAdv = listContains(advertised, mode);
        if (digitalVoiceHeldElsewhere(mode)) {
            results[mode] = QJsonObject{
                {QStringLiteral("advertised"), isAdv},
                {QStringLiteral("class"), QStringLiteral("skipped")},
                {QStringLiteral("reason"), QStringLiteral("another slice is in digital voice")}};
            continue;
        }
        // An alias can leave the receiver on the very next probe (CWU -> CW).
        // Step away using a different advertised mode, skipping known aliases.
        if (isAdv && same(slice->mode(), mode)) {
            QString baseline;
            for (const QString& candidate : probes) {
                if (!same(candidate, mode) && listContains(advertised, candidate)
                    && !listContains(differed, candidate) && !digitalVoiceHeldElsewhere(candidate)) {
                    baseline = candidate;
                    break;
                }
            }
            if (!baseline.isEmpty() && !probeMode(baseline).mode) {
                unconfirmed << baseline + QStringLiteral(" baseline");
                break;
            }
            if (!slice || diagnosticSlice() != slice.data() || !interruption().isEmpty()) { break; }
        }
        const bool sameModeWrite = !slice->receiveControlsConfirmed() && same(slice->mode(), mode);
        const ModeConfirmation confirmation = probeMode(mode, ModeProbe::MeasurePassband);
        if (!confirmation.mode) {
            results[mode] = QJsonObject{{QStringLiteral("advertised"), isAdv},
                                        {QStringLiteral("class"), QStringLiteral("inconclusive")}};
            const bool expected = isAdv || advertised.isEmpty();
            if (expected) { unconfirmed << mode; }
            if (!interruption().isEmpty() || (expected && !sameModeWrite)) { break; }
            continue;
        }
        const auto rx = slice->receiveObservation();
        const QString back = *rx.mode;
        const std::optional<int> hwData = slice->hardwareDataMode();
        QJsonObject entry{
            {QStringLiteral("advertised"), isAdv},
            {QStringLiteral("readback"), back},
        };
        if (confirmation.passband && rx.filterLowHz && rx.filterHighHz) {
            // FreeDV lower can arrive in positive audio offsets. Mirror the
            // fresh pair just as SliceModel does, without borrowing UI edges.
            const bool mirror = same(back, QStringLiteral("FDVL"))
                && *rx.filterLowHz >= 0 && *rx.filterHighHz > *rx.filterLowHz;
            const int lo = mirror ? -*rx.filterHighHz : *rx.filterLowHz;
            const int hi = mirror ? -*rx.filterLowHz : *rx.filterHighHz;
            const certmath::PassbandGeometry geom =
                certmath::classifyPassbandGeometry(back.toStdString(), lo, hi);
            entry[QStringLiteral("passband")] = QStringLiteral("%1..%2").arg(lo).arg(hi);
            entry[QStringLiteral("passbandGeometry")] =
                QString::fromLatin1(certmath::passbandGeometryName(geom));
            if (same(back, mode) && geom != certmath::PassbandGeometry::Valid) {
                badPassband << QStringLiteral("%1 (%2, %3..%4)")
                                   .arg(mode, QString::fromLatin1(certmath::passbandGeometryName(geom)))
                                   .arg(lo).arg(hi);
            }
        } else if (same(back, mode)) {
            entry[QStringLiteral("passbandGeometry")] = QStringLiteral("inconclusive");
            unconfirmed << mode + QStringLiteral(" filter");
        }
        if (hwData.has_value()) {
            entry[QStringLiteral("hardwareDataMode")] = *hwData;
        }

        if (same(back, mode)) {
            entry[QStringLiteral("class")] = QStringLiteral("retained");
            retained << mode;
            retainedHwData.insert(mode.toUpper(), hwData);
            if (!probeMode(back, ModeProbe::Rewrite).mode) {
                entry[QStringLiteral("rewritePreserved")] = QJsonValue::Null;
                unconfirmed << mode + QStringLiteral(" rewrite");
            } else {
                const QString afterMode = *slice->receiveObservation().mode;
                const std::optional<int> afterHwData = slice->hardwareDataMode();
                const bool held = same(afterMode, back) && hwData == afterHwData;
                entry[QStringLiteral("rewritePreserved")] = held;
                if (!held) {
                    entry[QStringLiteral("rewriteReadback")] = afterMode;
                    if (afterHwData) {
                        entry[QStringLiteral("rewriteHardwareDataMode")] = *afterHwData;
                    }
                    rewriteDrifted << QStringLiteral("%1 (mode %2->%3, hwData %4->%5)")
                                          .arg(mode, back, afterMode,
                                               hwData ? QString::number(*hwData) : QStringLiteral("none"),
                                               afterHwData ? QString::number(*afterHwData) : QStringLiteral("none"));
                }
            }
        } else {
            differed << mode;
        }
        results[mode] = entry;
    }

    // Re-probe each differing mode from a known different baseline to separate
    // honest refusal from alias collapse or instability.
    QStringList advertisedFailed;
    QStringList aliased;
    QStringList refused;
    QStringList unstable;
    for (const QString& mode : differed) {
        if (digitalVoiceHeldElsewhere(mode)) { continue; }
        QJsonObject entry = results[mode].toObject();
        const bool isAdv = entry.value(QStringLiteral("advertised")).toBool();
        const QString first = entry.value(QStringLiteral("readback")).toString();
        QString baseline;
        for (const QString& r : retained) {
            if (!same(r, first) && !digitalVoiceHeldElsewhere(r)) {
                baseline = r;
                break;
            }
        }
        if (baseline.isEmpty()) {
            entry[QStringLiteral("class")] = QStringLiteral("unclassified");
            results[mode] = entry;
            unstable << (mode + QStringLiteral("->") + first);
            if (isAdv) { advertisedFailed << (mode + QStringLiteral(" (unclassified)")); }
            continue;
        }
        if (!probeMode(baseline).mode || !same(*slice->receiveObservation().mode, baseline)
            || !probeMode(mode).mode) {
            entry[QStringLiteral("class")] = QStringLiteral("inconclusive");
            results[mode] = entry;
            unconfirmed << mode + QStringLiteral(" reprobe");
            if (!interruption().isEmpty()) { break; }
            continue;
        }
        const QString again = *slice->receiveObservation().mode;
        const certmath::ModeReadback cls = certmath::classifyModeReadback(
            false, same(again, baseline), same(again, first));
        entry[QStringLiteral("reprobeFrom")] = baseline;
        entry[QStringLiteral("reprobeReadback")] = again;
        switch (cls) {
        case certmath::ModeReadback::Refused:
            entry[QStringLiteral("class")] = QStringLiteral("refused");
            refused << mode;
            if (isAdv) { advertisedFailed << (mode + QStringLiteral(" (refused)")); }
            break;
        case certmath::ModeReadback::Alias:
            entry[QStringLiteral("class")] = QStringLiteral("alias");
            aliased << (mode + QStringLiteral("->") + first);
            if (isAdv) {
                advertisedFailed << QStringLiteral("%1 (aliased to %2)").arg(mode, first);
            }
            break;
        default:
            entry[QStringLiteral("class")] = QStringLiteral("unstable");
            unstable << (mode + QStringLiteral("->") + first + QStringLiteral(", then ") + again);
            if (isAdv) { advertisedFailed << (mode + QStringLiteral(" (unstable)")); }
            break;
        }
        results[mode] = entry;
    }

    // Check voice/data pair separation when hardware DATA state is observed.
    QJsonObject dataPairs;
    QStringList dataIssues;
    const std::pair<const char*, const char*> kDataPairs[] = {
        {"USB", "DIGU"}, {"LSB", "DIGL"}, {"FM", "DFM"}, {"AM", "DAM"},
    };
    for (const auto& [voiceName, dataName] : kDataPairs) {
        const QString vKey = QString::fromLatin1(voiceName);
        const QString dKey = QString::fromLatin1(dataName);
        if (!retainedHwData.contains(vKey) || !retainedHwData.contains(dKey)) {
            continue;
        }
        const std::optional<int> vData = retainedHwData.value(vKey);
        const std::optional<int> dData = retainedHwData.value(dKey);
        const certmath::DataModeSeparation sep = certmath::classifyDataModePair(vData, dData);
        dataPairs[QStringLiteral("%1/%2").arg(vKey, dKey)] = QJsonObject{
            {QStringLiteral("voiceHwData"), vData ? QJsonValue(*vData) : QJsonValue()},
            {QStringLiteral("dataHwData"), dData ? QJsonValue(*dData) : QJsonValue()},
            {QStringLiteral("separation"),
             QString::fromLatin1(certmath::dataModeSeparationName(sep))},
        };
        if (sep != certmath::DataModeSeparation::Unobserved
            && sep != certmath::DataModeSeparation::Separated) {
            dataIssues << QStringLiteral("%1/%2 (%3)")
                              .arg(vKey, dKey,
                                   QString::fromLatin1(certmath::dataModeSeparationName(sep)));
        }
    }

    const bool restored = slice && !restore.isEmpty() && probeMode(restore).mode
        && same(*slice->receiveObservation().mode, restore);
    const std::optional<int> restoredHwData = restored ? slice->hardwareDataMode() : std::nullopt;
    if (!restored || (restoreHwData && !restoredHwData)) {
        unconfirmed << QStringLiteral("initial mode/DATA restoration");
    } else if (restoreHwData && restoreHwData != restoredHwData) {
        dataIssues << QStringLiteral("initial %1 lost hardware DATA state (%2 -> %3) on restore")
                          .arg(restore).arg(*restoreHwData).arg(*restoredHwData);
    }

    // The run owns slice 0 only. Snapshot other receivers without driving
    // them or carrying their identities across a nested event loop.
    QJsonObject secondarySlices;
    if (slice && diagnosticSlice() == slice.data() && interruption().isEmpty()) {
        for (const SliceModel* extra : m_radio->slices()) {
            if (!extra || extra == slice.data()) { continue; }
            const auto& rx = extra->receiveObservation();
            QJsonObject row{{QStringLiteral("readOnly"), true}};
            if (rx.mode) { row[QStringLiteral("readback")] = *rx.mode; }
            if (rx.filterLowHz && rx.filterHighHz) {
                row[QStringLiteral("passband")] =
                    QStringLiteral("%1..%2").arg(*rx.filterLowHz).arg(*rx.filterHighHz);
            }
            if (const auto data = extra->hardwareDataMode()) {
                row[QStringLiteral("hardwareDataMode")] = *data;
            }
            secondarySlices[QString::number(extra->sliceId())] = row;
        }
    }

    QJsonObject measured;
    measured[QStringLiteral("advertisedModes")] = QJsonArray::fromStringList(advertised);
    measured[QStringLiteral("modes")] = results;
    if (!dataPairs.isEmpty()) {
        measured[QStringLiteral("dataPairs")] = dataPairs;
    }
    if (restoreHwData.has_value()) {
        measured[QStringLiteral("initialMode")] = restore;
        measured[QStringLiteral("initialHardwareDataMode")] = *restoreHwData;
        if (restoredHwData.has_value()) {
            measured[QStringLiteral("restoredHardwareDataMode")] = *restoredHwData;
            measured[QStringLiteral("initialStatePreserved")] = restoredHwData == restoreHwData;
        }
    }
    if (!secondarySlices.isEmpty()) {
        measured[QStringLiteral("secondarySlices")] = secondarySlices;
    }

    QStringList parts;
    if (!advertisedFailed.isEmpty()) {
        parts << QStringLiteral("advertised modes failed round trip: ")
                     + advertisedFailed.join(QStringLiteral(", "));
    }
    if (!rewriteDrifted.isEmpty()) {
        parts << QStringLiteral("idempotent rewrite changed mode or hardware DATA state: ")
                     + rewriteDrifted.join(QStringLiteral(", "));
    }
    if (!badPassband.isEmpty()) {
        parts << QStringLiteral("invalid passband geometry: ")
                     + badPassband.join(QStringLiteral(", "));
    }
    if (!dataIssues.isEmpty()) {
        parts << QStringLiteral("hardware DATA separation/preservation issue: ")
                     + dataIssues.join(QStringLiteral(", "));
    }
    if (!unconfirmed.isEmpty()) {
        parts << QStringLiteral("INCONCLUSIVE — missing report for ")
                     + unconfirmed.join(QStringLiteral(", "));
    }
    if (const QString stopped = interruption(); !stopped.isEmpty()) {
        parts << QStringLiteral("INCONCLUSIVE — stopped early: ") + stopped;
    }
    if (!aliased.isEmpty()) {
        parts << QStringLiteral(
            "unadvertised/aliased modes collapsed: %1")
            .arg(aliased.join(QStringLiteral(", ")));
    }
    if (!refused.isEmpty() && advertised.isEmpty()) {
        parts << QStringLiteral("refused: %1").arg(refused.join(QStringLiteral(", ")));
    }
    if (!unstable.isEmpty()) {
        parts << QStringLiteral("did not settle on one answer: %1")
                     .arg(unstable.join(QStringLiteral(", ")));
    }
    const QString concern = parts.isEmpty()
        ? QString()
        : parts.join(QStringLiteral("; "));

    record(QStringLiteral("mode-map"),
           QStringLiteral("Every advertised mode survives round trip, rewrite, and passband geometry"),
           measured,
           QStringLiteral(
               "Probes slice->modeList() first and canonical cross-radio modes second. "
               "Each retained mode is checked for passband geometry, idempotent rewrite "
               "(mode + hardware DATA preservation), voice/data DATA separation where "
               "reported, and initial-state restoration on slice 0. Secondary slices are read-only. "
               "READBACK IS NOT PROOF of demodulation or a physical radio effect."),
           concern,
           QStringLiteral("mode map"));
}

void RadioCertification::stagePassbandTuning(const Options& o)
{
    if (!m_radio) { return; }
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice) { return; }

    auto same = [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) == 0;
    };
    const QStringList advertised = slice->modeList();
    auto supports = [&](const QString& m) {
        if (advertised.isEmpty()) { return true; }
        for (const QString& a : advertised) {
            if (same(a, m)) { return true; }
        }
        return false;
    };

    const QString restoreMode = slice->mode();

    struct TransitionSpec {
        const char* from;
        const char* to;
        bool expectWider;
        bool expectPolarityFlip;
        bool expectCarrierStraddle;
    };
    static constexpr TransitionSpec kTransitions[] = {
        {"CW",   "DIGU", true,  false, false},
        {"USB",  "LSB",  false, true,  false},
        {"DIGU", "DIGL", false, true,  false},
        {"USB",  "AM",   false, false, true},
        {"USB",  "DAM",  false, false, true},
        {"USB",  "FM",   false, false, true},
        {"USB",  "DFM",  false, false, true},
        {"AM",   "WFM",  true,  false, true},
    };

    QJsonObject transitions;
    QStringList problems;
    for (const TransitionSpec& spec : kTransitions) {
        const QString fromMode = QString::fromLatin1(spec.from);
        const QString toMode = QString::fromLatin1(spec.to);
        if (!supports(fromMode) || !supports(toMode)) { continue; }
        const QString key = QStringLiteral("%1->%2").arg(fromMode, toMode);
        const auto capture = [&](const QString& mode) -> std::optional<std::pair<int, int>> {
            if (!probeMode(mode, ModeProbe::MeasurePassband).passband) { return std::nullopt; }
            const auto& rx = slice->receiveObservation();
            if (!same(*rx.mode, mode) || !rx.filterLowHz || !rx.filterHighHz) {
                return std::nullopt;
            }
            return std::pair{*rx.filterLowHz, *rx.filterHighHz};
        };
        // A same-mode rewrite can be silent. Use the other endpoint to
        // establish a real transition before sampling the starting filter.
        const bool stepAway = slice && same(slice->mode(), fromMode);
        const bool ready = !stepAway
            || (probeMode(toMode).mode && same(*slice->receiveObservation().mode, toMode));
        const auto from = ready ? capture(fromMode) : std::nullopt;
        const auto to = from ? capture(toMode) : std::nullopt;
        if (!from || !to) {
            transitions[key] = QJsonObject{{QStringLiteral("result"), QStringLiteral("inconclusive")}};
            problems << QStringLiteral("INCONCLUSIVE — %1 mode or passband unconfirmed").arg(key);
            if (!interruption().isEmpty() || advertised.isEmpty()) { break; }
            continue;
        }
        const auto [fromLo, fromHi] = *from;
        const auto [toLo, toHi] = *to;
        // Per-mode memories can deliberately select equally narrow filters.
        // Only identical CW edges suggest that DIGU inherited the CW filter.
        const bool expectWider = spec.expectWider && (fromMode != QLatin1String("CW") || *from == *to);
        const certmath::PassbandTransitionResult res = certmath::classifyPassbandTransition(
            toMode.toStdString(), fromLo, fromHi, toLo, toHi,
            expectWider, spec.expectPolarityFlip, spec.expectCarrierStraddle);
        const char* status = res == certmath::PassbandTransitionResult::Valid ? "valid"
            : res == certmath::PassbandTransitionResult::DidNotWiden ? "did-not-widen"
            : res == certmath::PassbandTransitionResult::DidNotFlipPolarity ? "did-not-flip-polarity"
            : res == certmath::PassbandTransitionResult::DidNotStraddleCarrier ? "did-not-straddle-carrier"
            : "target-invalid";
        transitions[key] = QJsonObject{
            {QStringLiteral("fromPassband"), QStringLiteral("%1..%2").arg(fromLo).arg(fromHi)},
            {QStringLiteral("toPassband"), QStringLiteral("%1..%2").arg(toLo).arg(toHi)},
            {QStringLiteral("fromWidthHz"), qint64(fromHi) - fromLo},
            {QStringLiteral("toWidthHz"), qint64(toHi) - toLo},
            {QStringLiteral("result"), QString::fromLatin1(status)},
        };
        if (res != certmath::PassbandTransitionResult::Valid) {
            problems << QStringLiteral("%1: %2 (%3..%4 -> %5..%6)")
                            .arg(key, QString::fromLatin1(status))
                            .arg(fromLo).arg(fromHi).arg(toLo).arg(toHi);
        }
    }

    QJsonObject widthProbe;
    const QString widthMode = supports(QStringLiteral("USB")) ? QStringLiteral("USB") : o.mode;
    if (!supports(widthMode) || (widthMode != QLatin1String("USB") && widthMode != QLatin1String("DIGU"))) {
        widthProbe[QStringLiteral("skippedReason")] = QStringLiteral("no supported upper-sideband width probe");
    } else if (probeMode(widthMode, ModeProbe::MeasurePassband).passband
               && same(*slice->receiveObservation().mode, widthMode)) {
        const auto before = slice->receiveObservation();
        const auto hasMutablePreset = [&] {
            const RxFilterControl control = m_radio->backendCapabilities().filterControlForSlice(slice->sliceId());
            return control.selectedPresetId != 0 || !control.presets.isEmpty();
        };
        widthProbe[QStringLiteral("mode")] = widthMode;
        // Effective edges cannot recover a saved slot's IF width and both
        // tuning offsets. Even writing the original edges can change the slot.
        if (hasMutablePreset()) {
            widthProbe[QStringLiteral("skippedReason")] =
                QStringLiteral("saved filter settings cannot be restored from passband edges");
        } else if (before.filterLowHz && before.filterHighHz && *before.filterLowHz < *before.filterHighHz) {
            quint64 epoch = slice->userFilterEpoch();
            const auto stillOurs = [&] {
                return slice && diagnosticSlice() == slice.data() && interruption().isEmpty()
                    && slice->userFilterEpoch() == epoch && slice->receiveObservation().mode == before.mode
                    && !hasMutablePreset();
            };
            const auto measureWidth = [&](const QString& name, int low, int high) -> std::optional<qint64> {
                if (!stillOurs()) { return std::nullopt; }
                widthProbe[QStringLiteral("requested") + name] = QStringLiteral("%1..%2").arg(low).arg(high);
                ++epoch;
                if (m_sliceRun) {
                    m_sliceRun->filterRestore = {*before.mode, *before.filterLowHz, *before.filterHighHz, epoch};
                }
                if (!probeFilter(low, high) || !stillOurs()) { return std::nullopt; }
                const auto& rx = slice->receiveObservation();
                const int lo = *rx.filterLowHz;
                const int hi = *rx.filterHighHz;
                widthProbe[QStringLiteral("readback") + name] = QStringLiteral("%1..%2").arg(lo).arg(hi);
                if (certmath::classifyPassbandGeometry(widthMode.toStdString(), lo, hi)
                    != certmath::PassbandGeometry::Valid) {
                    widthProbe[QStringLiteral("geometryValid")] = false;
                }
                return qint64(hi) - lo;
            };
            const auto narrow = measureWidth(QStringLiteral("Narrow"), 100, 1900);
            const auto wide = narrow ? measureWidth(QStringLiteral("Wide"), 100, 2800) : std::nullopt;
            if (narrow && wide) {
                const bool monotonic = *narrow > 0 && *wide > *narrow;
                const bool geometry = widthProbe.value(QStringLiteral("geometryValid")).toBool(true);
                widthProbe[QStringLiteral("monotonic")] = monotonic;
                widthProbe[QStringLiteral("geometryValid")] = geometry;
                if (!monotonic || !geometry) {
                    problems << QStringLiteral("passband width tuning in %1 did not respond cleanly (%2 vs %3 Hz)")
                                    .arg(widthMode).arg(*narrow).arg(*wide);
                }
            }
            const auto restoredWidth = measureWidth(QStringLiteral("Restore"),
                                                    *before.filterLowHz, *before.filterHighHz);
            if (m_sliceRun && restoredWidth) { m_sliceRun->filterRestore.reset(); }
            if (!restoredWidth) {
                widthProbe[QStringLiteral("result")] = QStringLiteral("inconclusive");
                problems << QStringLiteral("INCONCLUSIVE — filter restoration skipped or unconfirmed");
            } else {
                const auto& after = slice->receiveObservation();
                const bool restored = before.filterLowHz == after.filterLowHz
                    && before.filterHighHz == after.filterHighHz;
                widthProbe[QStringLiteral("restored")] = restored;
                if (!restored) {
                    problems << QStringLiteral("filter restoration mismatch in %1 (requested %2, reported %3)")
                                    .arg(widthMode, widthProbe["requestedRestore"].toString(),
                                         widthProbe["readbackRestore"].toString());
                }
            }
        }
    }
    if (widthProbe.contains(QStringLiteral("skippedReason"))) {
        widthProbe[QStringLiteral("result")] = QStringLiteral("skipped");
    } else if (!widthProbe.contains(QStringLiteral("monotonic"))) {
        widthProbe[QStringLiteral("result")] = QStringLiteral("inconclusive");
        problems << QStringLiteral("INCONCLUSIVE — missing mode or filter report for width tuning");
    }
    if (!restoreMode.isEmpty() && (!probeMode(restoreMode).mode
                                  || !same(*slice->receiveObservation().mode, restoreMode))) {
        problems << QStringLiteral("INCONCLUSIVE — mode restoration unconfirmed");
    }

    QJsonObject measured{
        {QStringLiteral("transitions"), transitions},
        {QStringLiteral("widthTuning"), widthProbe},
    };
    record(QStringLiteral("passband-tuning"),
           QStringLiteral("Passband polarity and width follow mode transitions and filter tuning"),
           measured,
           QStringLiteral(
               "Exercises mode-family passband transitions (CW->DIGU edge retention, USB<->LSB "
               "and DIGU<->DIGL polarity flips, carrier-straddling AM/DAM/FM/DFM/WFM) and "
               "verifies narrow/wide filter width tuning responds monotonically."),
           problems.join(QStringLiteral("; ")),
           QStringLiteral("passband tuning"));
}

void RadioCertification::stageSquelchModeConsistency(const Options& o)
{
    if (!m_radio) { return; }
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice) { return; }

    const RadioCapabilities caps = m_radio->backendCapabilities();
    const QStringList advertised = slice->modeList();
    const QStringList checkModes = advertised.isEmpty()
        ? QStringList{QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("CW"),
                      QStringLiteral("AM"), QStringLiteral("FM"), QStringLiteral("DFM"),
                      QStringLiteral("DIGU"), QStringLiteral("DIGL"), QStringLiteral("RTTY")}
        : advertised;

    auto same = [](const QString& a, const QString& b) {
        return a.compare(b, Qt::CaseInsensitive) == 0;
    };
    auto modeUnavailableInCapability = [&](const QString& mode) {
        if (caps.squelchLevelScale) {
            if (caps.squelchLevelScale->controlUnavailableModes.contains(mode, Qt::CaseInsensitive)) {
                return true;
            }
            if (caps.squelchLevelScale->modesExclusive) {
                return !caps.squelchLevelScale->appliesTo(mode);
            }
        }
        return false;
    };
    // Mirrors ModeFilters::squelchAvailableInMode() without crossing into gui/.
    auto uiPolicyDisables = [&](const QString& mode) {
        if (modeUnavailableInCapability(mode)) { return true; }
        if (caps.hasModeIndependentSquelch
            || (caps.squelchLevelScale && caps.squelchLevelScale->modesExclusive)) { return false; }
        const QString u = mode.toUpper();
        return isDecoderDataMode(u) || isCwMode(u);
    };

    QJsonObject policyByMode;
    QStringList policyIssues;
    const bool diguDisabled = uiPolicyDisables(QStringLiteral("DIGU"));
    for (const QString& mode : checkModes) {
        const QString u = mode.toUpper();
        const bool capDisabled = modeUnavailableInCapability(u);
        const bool uiDisabled = uiPolicyDisables(u);
        const bool isDataLike = isDecoderDataMode(u);
        const bool capExplicitlyListsData = caps.squelchLevelScale
            && !caps.squelchLevelScale->controlUnavailableModes.isEmpty();
        bool consistent = true;
        if (!caps.hasModeIndependentSquelch && !capExplicitlyListsData
            && !(caps.squelchLevelScale && caps.squelchLevelScale->modesExclusive)
            && isDataLike && uiDisabled != diguDisabled) {
            consistent = false;
            policyIssues << QStringLiteral("%1 squelch disabled=%2 disagrees with DIGU disabled=%3")
                                .arg(u).arg(uiDisabled).arg(diguDisabled);
        }
        policyByMode[u] = QJsonObject{
            {QStringLiteral("capabilityDisabled"), capDisabled},
            {QStringLiteral("effectiveDisabled"), uiDisabled},
            {QStringLiteral("matchesDigu"), uiDisabled == diguDisabled},
            {QStringLiteral("analogVoice"), isAnalogVoiceMode(u)},
            {QStringLiteral("consistent"), consistent},
        };
    }

    // Live non-keying transition probe: when squelch starts OFF, stepping from
    // voice -> data/CW -> voice must never unexpectedly activate radio squelch.
    QJsonObject transitionCheck;
    QStringList activationIssues;
    const QString restoreMode = slice->mode();
    QString voiceMode;
    for (const QString& candidate : {QStringLiteral("USB"), QStringLiteral("LSB"), QStringLiteral("AM")}) {
        if (checkModes.contains(candidate, Qt::CaseInsensitive)) {
            voiceMode = candidate;
            break;
        }
    }
    QStringList nonVoiceTargets;
    for (const QString& candidate : {QStringLiteral("DIGU"), QStringLiteral("DFM"),
                                     QStringLiteral("DAM"), QStringLiteral("RTTY"), QStringLiteral("CW")}) {
        if (checkModes.contains(candidate, Qt::CaseInsensitive)) {
            nonVoiceTargets << candidate;
        }
    }
    const auto select = [&](const QString& mode, ModeProbe probe = ModeProbe::Select) {
        return probeMode(mode, probe).mode && same(*slice->receiveObservation().mode, mode);
    };
    const auto automatic = [&] {
        return slice && (slice->automaticSquelch() || slice->displayAutoSquelch()
                         || (o.autoSquelchEngaged && o.autoSquelchEngaged().value_or(false)));
    };
    const auto sampleVoice = [&]() -> std::optional<bool> {
        if (!select(voiceMode, ModeProbe::MeasureSquelch) || automatic() || !slice) {
            return std::nullopt;
        }
        return slice->receiveReportCounts().squelchOnForMode;
    };
    QStringList missing;
    if (voiceMode.isEmpty() || nonVoiceTargets.isEmpty()) {
        transitionCheck[QStringLiteral("skippedReason")] = QStringLiteral("no supported voice/data pair");
    } else if (automatic()) {
        transitionCheck[QStringLiteral("skippedReason")] = QStringLiteral("automatic squelch is active");
    } else {
        QJsonObject steps;
        transitionCheck[QStringLiteral("voiceMode")] = voiceMode;
        const std::optional<bool> initial = sampleVoice();
        if (!initial) {
            missing << voiceMode;
        } else if (*initial) {
            transitionCheck[QStringLiteral("startedOff")] = false;
            transitionCheck[QStringLiteral("skippedReason")] =
                QStringLiteral("squelch was already ON in %1").arg(voiceMode);
        } else {
            transitionCheck[QStringLiteral("startedOff")] = true;
            for (const QString& target : nonVoiceTargets) {
                const QString key = QStringLiteral("%1->%2->%1").arg(voiceMode, target);
                const std::optional<bool> endedOn = select(target) ? sampleVoice() : std::nullopt;
                if (!endedOn) {
                    missing << key;
                    steps[key] = QJsonObject{{QStringLiteral("result"), QStringLiteral("inconclusive")}};
                    break;
                }
                const certmath::SquelchConsistency cls =
                    certmath::classifySquelchTransition(true, *endedOn, true);
                steps[key] = QJsonObject{
                    {QStringLiteral("endedSquelchOn"), *endedOn},
                    {QStringLiteral("consistent"), cls == certmath::SquelchConsistency::Consistent},
                };
                if (cls == certmath::SquelchConsistency::UnexpectedActivation) {
                    activationIssues << key + QStringLiteral(" turned squelch ON");
                    break;
                }
            }
        }
        transitionCheck[QStringLiteral("steps")] = steps;
        if (slice && !restoreMode.isEmpty() && !same(slice->mode(), restoreMode) && !select(restoreMode)) {
            missing << QStringLiteral("restore %1").arg(restoreMode);
        }
    }

    QJsonObject measured{
        {QStringLiteral("hasModeIndependentSquelch"), caps.hasModeIndependentSquelch},
        {QStringLiteral("policyByMode"), policyByMode},
        {QStringLiteral("transitionCheck"), transitionCheck},
    };
    QStringList concerns;
    if (!missing.isEmpty()) {
        concerns << QStringLiteral("INCONCLUSIVE — no confirmed mode and manual squelch state for ")
                         + missing.join(QStringLiteral(", "));
    }
    if (!activationIssues.isEmpty()) {
        concerns << QStringLiteral("unexpected squelch activation: ")
                        + activationIssues.join(QStringLiteral(", "));
    }
    if (!policyIssues.isEmpty()) {
        concerns << QStringLiteral("squelch mode policy disagreement: ")
                        + policyIssues.join(QStringLiteral(", "));
    }
    record(QStringLiteral("squelch-mode-consistency"),
           QStringLiteral("Squelch availability and state remain consistent across mode transitions"),
           measured,
           QStringLiteral(
               "Audits squelch-mode policy across every advertised mode and verifies that "
               "voice -> data/CW -> voice transitions never activate squelch when it started OFF."),
           concerns.join(QStringLiteral("; ")),
           QStringLiteral("squelch mode consistency"));
}

void RadioCertification::stageModeContractAudit()
{
    if (!m_radio) { return; }
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice) { return; }

    QStringList modes = slice->modeList();
    if (modes.isEmpty()) {
        modes = QStringList{slice->mode()};
    }

    QJsonObject perMode;
    QStringList issues;
    for (const QString& rawMode : modes) {
        const QString m = rawMode.trimmed().toUpper();
        if (m.isEmpty() || !digitalVoiceModeSelectable(m)) { continue; }

        const bool expectStraddle = certmath::isCarrierStraddlingMode(m.toStdString());
        const bool sliceStraddles = SliceModel::filterCarrierStraddlingFamily(m);
        const bool storable = MemoryFields::isStorableMode(m);
        const int rigProbeWidth = (m == QLatin1String("WFM") || m == QLatin1String("WBFM"))
            ? 200000 : 6000;
        const QString hamlib = RigctlProtocol::smartsdrToHamlib(m);
        const QString rigctlEcho = RigctlProtocol::hamlibToSmartSDR(hamlib, m, modes);
        const auto [rigLo, rigHi] = RigctlProtocol::passbandEdges(
            m, rigProbeWidth, slice->rttyShift(), slice->rttyCarrierLowCutHz());
        const certmath::PassbandGeometry rigGeom =
            certmath::classifyPassbandGeometry(m.toStdString(), rigLo, rigHi);
        const QString kenwood = SmartCatProtocol::modeToKenwood(m);
        const QString zz = SmartCatProtocol::modeToZZ(m);
        const QString tci = TciProtocol::smartsdrToTci(m);
        bool tciAccepted = false;
        const QString tciEcho = TciProtocol::tciToSmartSDR(tci, m, &tciAccepted);

        const bool isUsbLike = (m == QLatin1String("USB") || m == QLatin1String("DIGU")
                                || m == QLatin1String("FDV") || m == QLatin1String("FDVU")
                                || m == QLatin1String("NT"));
        const bool hamlibFallback = !isUsbLike && hamlib == QLatin1String("USB");
        const bool kenwoodFallback = !isUsbLike && kenwood == QLatin1String("2");
        const bool zzFallback = !isUsbLike && zz == QLatin1String("01");
        const bool tciFallback = !isUsbLike && tci == QLatin1String("usb");

        QStringList modeProblems;
        if (expectStraddle != sliceStraddles) {
            modeProblems << QStringLiteral("SliceModel::filterCarrierStraddlingFamily=%1 (expected %2)")
                                .arg(sliceStraddles).arg(expectStraddle);
        }
        if (!storable) {
            modeProblems << QStringLiteral("MemoryFields::isStorableMode=false");
        }
        if (hamlibFallback) {
            modeProblems << QStringLiteral("RigctlProtocol::smartsdrToHamlib fell back to USB");
        }
        if (rigctlEcho != m) {
            modeProblems << QStringLiteral("rigctl mode echo %1 -> %2 -> %3").arg(m, hamlib, rigctlEcho);
        }
        if (rigGeom != certmath::PassbandGeometry::Valid) {
            modeProblems << QStringLiteral("RigctlProtocol::passbandEdges=%1..%2 (%3)")
                                .arg(rigLo).arg(rigHi)
                                .arg(QString::fromLatin1(certmath::passbandGeometryName(rigGeom)));
        }
        if (kenwoodFallback) {
            modeProblems << QStringLiteral("SmartCatProtocol::modeToKenwood fell back to USB(2)");
        }
        if (zzFallback) {
            modeProblems << QStringLiteral("SmartCatProtocol::modeToZZ fell back to USB(01)");
        }
        if (tciFallback) {
            modeProblems << QStringLiteral("TciProtocol::smartsdrToTci fell back to usb");
        }
        if (!tciAccepted || tciEcho != m) {
            modeProblems << QStringLiteral("TCI mode echo %1 -> %2 -> %3")
                                .arg(m, tci, tciAccepted ? tciEcho : QStringLiteral("refused"));
        }

        perMode[m] = QJsonObject{
            {QStringLiteral("analogVoice"), isAnalogVoiceMode(m)},
            {QStringLiteral("cw"), isCwMode(m)},
            {QStringLiteral("carrierStraddling"), sliceStraddles},
            {QStringLiteral("expectedCarrierStraddling"), expectStraddle},
            {QStringLiteral("memoryStorable"), storable},
            {QStringLiteral("rigctl"), hamlib},
            {QStringLiteral("rigctlEcho"), rigctlEcho},
            {QStringLiteral("rigctlPassband"), QStringLiteral("%1..%2").arg(rigLo).arg(rigHi)},
            {QStringLiteral("smartCatKenwood"), kenwood},
            {QStringLiteral("smartCatZz"), zz},
            {QStringLiteral("tci"), tci},
            {QStringLiteral("tciEcho"), tciAccepted ? QJsonValue(tciEcho) : QJsonValue::Null},
            {QStringLiteral("problems"), QJsonArray::fromStringList(modeProblems)},
        };
        if (!modeProblems.isEmpty()) {
            issues << QStringLiteral("%1: %2").arg(m, modeProblems.join(QStringLiteral(", ")));
        }
    }

    record(QStringLiteral("mode-contract-audit"),
           QStringLiteral("Advertised modes agree across SliceModel, Memory, Rigctl, SmartCAT, and TCI"),
           perMode,
           QStringLiteral(
               "Checks every mode the slice advertises against RadioModel/SliceModel polarity, "
               "MemoryFields storage, RigctlProtocol, SmartCatProtocol, and TciProtocol to catch "
               "lossy rigctl and TCI echoes, silent USB fallbacks or missing carrier-straddling rules."),
           issues.join(QStringLiteral("; ")),
           QStringLiteral("mode contract audit"));
}

void RadioCertification::stageConsumerAgreement(const Options& o)
{
    // The panadapter and the demodulator are INDEPENDENT consumers of the same
    // IQ buffer, and on the HL2 each was wired to the other's convention. The
    // audio was right at normal tuning and the panadapter was visibly mirrored —
    // and the panadapter, the one instrument with no compensating error, was the
    // easiest to dismiss as "a display bug".
    //
    // This stage does not try to decide which is right. It reports whether they
    // agree, because a disagreement means one of them is compensating for
    // something and that is the fact worth surfacing.
    if (!m_radio)
        return;

    QJsonObject m{
        {QStringLiteral("note"), QStringLiteral(
            "Requires a signal OFF the pan centre. A mirror is invisible on its "
            "own axis, which is how a live sideband sweep once confirmed 'all "
            "four modes correct' while the display was plainly mirrored.")},
        {QStringLiteral("referenceCarrierMhz"), o.referenceCarrierMhz},
        {QStringLiteral("dialOffsetHz"), o.referenceOffsetHz},
    };

    record(QStringLiteral("consumer-agreement"),
           QStringLiteral("Panadapter and demodulator agree on which side a signal is"),
           m,
           QStringLiteral(
               "Park a known carrier off-centre, then compare where the "
               "panadapter draws it against which sideband recovers it. They are "
               "independent consumers and can disagree."),
           QStringLiteral(
               "NOT YET AUTOMATED — needs a spectrum tap through the seam. Until "
               "then this is an operator check, and it is the one that found the "
               "receive inversion"),
           QStringLiteral("consumer agreement"));
}

void RadioCertification::stageZeroShift(const Options& o)
{
    // Two compensating errors cancel at any non-zero shift, so a measurement
    // taken at normal off-centre tuning sees a corrected result and proves
    // nothing. Zero shift is the one geometry where nothing can compensate.
    //
    // Force it by exploiting the NCO re-centre rule: tune far enough that the
    // NCO must jump, then land on the target, and the NCO follows it exactly.
    if (!m_radio)
        return;
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice)
        return;

    const double target = o.referenceCarrierMhz - (o.referenceOffsetHz / 1.0e6);
    if (!setDiagnosticFrequency(target - 3.0)) { return; }
    spin(1200);
    if (!setDiagnosticFrequency(target)) { return; }
    spin(1500);
    if (!slice || diagnosticSlice() != slice.data()) { return; }

    QJsonObject m{
        {QStringLiteral("dialMhz"), slice->frequency()},
        {QStringLiteral("intendedMhz"), target},
        {QStringLiteral("method"), QStringLiteral(
            "tuned 3 MHz away to force an NCO jump, then landed on the target so "
            "the NCO follows and the slice shift is exactly zero")},
    };

    record(QStringLiteral("zero-shift"),
           QStringLiteral("Establish the zero-shift geometry"),
           m,
           QStringLiteral(
               "Any handedness measurement taken at a non-zero shift can be "
               "corrected by a second, opposite error. This puts the radio in the "
               "one geometry where that cannot happen — do the sideband checks "
               "from here."),
           slice->frequency() > 0.0 ? QString()
                                    : QStringLiteral("could not establish a dial frequency"),
           QStringLiteral("zero-shift geometry"));
}

void RadioCertification::stageRxSidebands(const Options& o)
{
    // All FOUR SSB-family modes against a known off-centre carrier. Not one mode,
    // and not at the pan centre.
    //
    // A sideband test that runs in a single mode proves nothing about handedness:
    // hl2_shift_test validated in LSB, the one mode the inversion made correct,
    // and passed throughout.
    if (!m_audio || !m_radio)
        return;
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice)
        return;

    QJsonObject perMode;
    QMap<QString, bool> recovered;
    QString captureError;
    QStringList silentModes;
    for (const QString& mode : {QStringLiteral("USB"), QStringLiteral("LSB"),
                                QStringLiteral("DIGU"), QStringLiteral("DIGL")}) {
        if (!setDiagnosticMode(mode)) { return; }
        spin(900);
        if (!slice || diagnosticSlice() != slice.data()) { return; }
        // THE AGC THE MODE RAN WITH, as the slice publishes it after the mode
        // change. A backend may switch AGC per mode by design (the HL2 runs
        // DIGU/DIGL with AGC off, #5629), which moves the absolute level by
        // tens of dB and leaves the tone-to-background ratio alone. Recorded so
        // such a step is explained in the report instead of looking like a fault.
        const QJsonObject agc{
            {QStringLiteral("mode"), slice->agcMode()},
            {QStringLiteral("threshold"), slice->agcThreshold()},
            {QStringLiteral("offLevel"), slice->agcOffLevel()},
        };
        // The refusal is environmental (AETHER_AUTOMATION unset), so every
        // later mode would be refused alike.
        if (!armCapture(1500, QStringList{QStringLiteral("output")}, &captureError))
            break;
        spin(1700);
        const QJsonObject snap = m_audio->automationAudioCaptureSnapshot(true);

        // Take the rate from the CAPTURE, never from a constant.
        //
        // This originally used AudioEngine::DEFAULT_SAMPLE_RATE (24 kHz) while
        // the "output" tap runs at the audio DEVICE's rate — 48 kHz here. The
        // correlator therefore probed the wrong frequency and reported -80 to
        // -109 dB for every mode while the RMS plainly showed a 25 dB signal.
        // A tone detector that silently looks in the wrong place is worse than
        // no tone detector, because it reads as "no signal".
        double fs = 0.0;
        std::vector<float> mono;
        for (const QJsonValue& cv : snap.value(QStringLiteral("chunks")).toArray()) {
            const QJsonObject c = cv.toObject();
            const int ch = std::max(1, c.value(QStringLiteral("channels")).toInt(1));
            fs = c.value(QStringLiteral("sampleRate")).toDouble(fs);
            const QByteArray pcm = QByteArray::fromBase64(
                c.value(QStringLiteral("pcmBase64")).toString().toLatin1());
            const auto* f = reinterpret_cast<const float*>(pcm.constData());
            const int frames = static_cast<int>(pcm.size() / sizeof(float)) / ch;
            for (int n = 0; n < frames; ++n)
                mono.push_back(f[n * ch]);
        }
        if (fs <= 0.0)
            fs = AudioEngine::DEFAULT_SAMPLE_RATE;   // last resort, and reported

        // SEARCH A BAND, NOT A BIN. The reference carrier's frequency is exact;
        // our dial's is not. See tonePowerNear() — a coherent 1.5 s integration
        // is a ~0.67 Hz bin, and a 1 ppm error at 10 MHz lands ~10 Hz away, so
        // every mode reads the noise floor at once and the report says "deaf"
        // when it means "missed".
        //
        // JUDGED RELATIVE TO THE MODE'S OWN BACKGROUND, never against an
        // absolute floor: a mode whose AGC is off by design plays 29-41 dB
        // quieter on the HL2 and would read as deaf (certmath).
        const double tone = certmath::tonePowerNear(mono, o.referenceOffsetHz, fs,
                                                    kReferenceSearchSpanHz);
        const double all = rms(mono);
        const bool heard = !mono.empty() && certmath::toneRecovered(tone, all);
        recovered[mode] = heard;
        // An empty capture has no level: db() of nothing reads -240, which
        // looks like a measurement of a deaf receiver.
        const bool haveAudio = !mono.empty();
        if (!haveAudio)
            silentModes << mode;
        perMode[mode] = QJsonObject{
            {QStringLiteral("sampleRateHz"), fs},
            {QStringLiteral("toneSearchSpanHz"), kReferenceSearchSpanHz},
            {QStringLiteral("toneAtOffsetDb"), haveAudio ? QJsonValue(db(tone)) : QJsonValue()},
            {QStringLiteral("overallRmsDb"), haveAudio ? QJsonValue(db(all)) : QJsonValue()},
            {QStringLiteral("toneAboveBackgroundDb"),
             haveAudio ? QJsonValue(certmath::toneAboveBackgroundDb(tone, all)) : QJsonValue()},
            {QStringLiteral("recovered"), heard},
            {QStringLiteral("agc"), agc},
            {QStringLiteral("frames"), static_cast<int>(mono.size())},
        };
    }
    setDiagnosticMode(o.mode);

    if (!captureError.isEmpty()) {
        perMode[QStringLiteral("summary")] = QJsonObject{
            {QStringLiteral("pattern"), QStringLiteral("capture-unavailable")},
            {QStringLiteral("captureError"), captureError},
        };
        record(QStringLiteral("rx-sidebands"),
               QStringLiteral("All four SSB-family modes against a known carrier"),
               perMode,
               QStringLiteral("The receive-audio capture this stage measures with "
                              "could not be started."),
               captureUnavailableConcern(captureError),
               QStringLiteral("receive sidebands"));
        return;
    }

    const bool carrierAboveDial = o.referenceOffsetHz > 0.0;
    const certmath::RxSidebandPattern pattern = certmath::rxSidebandPattern(
        recovered.value(QStringLiteral("USB")), recovered.value(QStringLiteral("LSB")),
        recovered.value(QStringLiteral("DIGU")), recovered.value(QStringLiteral("DIGL")),
        carrierAboveDial);
    QString concern;
    QString patternName;
    switch (pattern) {
    case certmath::RxSidebandPattern::Expected:
        patternName = QStringLiteral("expected");
        break;
    case certmath::RxSidebandPattern::NoneRecovered:
        patternName = QStringLiteral("none-recovered");
        concern = QStringLiteral(
            "INCONCLUSIVE: no mode recovered the reference tone. With no antenna "
            "or no signal at the reference frequency every mode reads the noise "
            "floor, so this stage needs a real carrier present");
        break;
    case certmath::RxSidebandPattern::AllRecovered:
        patternName = QStringLiteral("all-recovered");
        concern = QStringLiteral(
            "all four modes recovered the tone; the dial is probably not where "
            "this stage thinks it is, or the carrier is wide enough to fill both "
            "sidebands");
        break;
    case certmath::RxSidebandPattern::PairsDisagree:
        patternName = QStringLiteral("pairs-disagree");
        concern = QStringLiteral(
            "USB and DIGU, or LSB and DIGL, disagree. Both members of a pair share "
            "a sideband, so one of them is demodulating the other side or is deaf");
        break;
    case certmath::RxSidebandPattern::Inverted:
        patternName = QStringLiteral("inverted");
        concern = QStringLiteral(
            "only the %1 pair recovered a carrier that sits %2 the dial: the "
            "receive sideband convention looks INVERTED")
            .arg(carrierAboveDial ? QStringLiteral("LSB/DIGL") : QStringLiteral("USB/DIGU"),
                 carrierAboveDial ? QStringLiteral("above") : QStringLiteral("below"));
        break;
    }
    // No audio at all is a missing audio path, not a quiet band: the
    // carrier caveat above is only true of modes that captured something.
    if (!silentModes.isEmpty()) {
        // The pattern is renamed with the concern: a silent mode counts as
        // "not recovered", so the switch above can name a pass.
        patternName = QStringLiteral("no-audio");
        concern = QStringLiteral(
            "INCONCLUSIVE — the capture armed but returned no audio in %1. The "
            "output tap delivered nothing, which is a missing receive-audio path, "
            "not a quiet band, so no sideband pattern can be read")
            .arg(silentModes.join(QStringLiteral(", ")));
    }
    perMode[QStringLiteral("summary")] = QJsonObject{
        {QStringLiteral("pattern"), patternName},
        {QStringLiteral("carrierAboveDial"), carrierAboveDial},
        {QStringLiteral("recoveredThresholdDb"), certmath::kRecoveredToneAboveBackgroundDb},
        {QStringLiteral("silentModes"), QJsonArray::fromStringList(silentModes)},
    };

    record(QStringLiteral("rx-sidebands"),
           QStringLiteral("All four SSB-family modes against a known carrier"),
           perMode,
           QStringLiteral(
               "With the dial parked so a known carrier sits at the configured "
               "offset, the modes whose passband covers that side should recover "
               "the tone and the other two should not. USB and DIGU should agree "
               "with each other, LSB and DIGL likewise, and the two pairs should "
               "disagree — if all four recover it, the dial is probably not where "
               "this stage thinks it is. Each mode is judged by how far the tone "
               "stands above the rest of its own audio (toneAboveBackgroundDb), "
               "not by its absolute level: a backend may run a mode with AGC off "
               "by design (recorded per mode under agc), and that mode then "
               "plays tens of dB quieter while hearing the carrier just as well."),
           concern,
           QStringLiteral("receive sidebands"));
}

void RadioCertification::stagePassbandAfterModeChange(const Options& o)
{
    // SetRXAMode DISCARDS a passband applied before it, so a backend that pushes
    // the filter and then the mode ends up with a sticky window. Arriving at DIGU
    // from CW handed the decoder a ~500 Hz passband and it decoded nothing, with
    // the mode indicator reading correctly the whole time.
    if (!m_radio)
        return;
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (!slice)
        return;

    if (!setDiagnosticMode(QStringLiteral("CW"))) { return; }
    spin(700);
    if (!slice || diagnosticSlice() != slice.data()) { return; }
    const int cwLow = slice->filterLow(), cwHigh = slice->filterHigh();
    if (!setDiagnosticMode(QStringLiteral("DIGU"))) { return; }
    spin(700);
    if (!slice || diagnosticSlice() != slice.data()) { return; }
    const int digLow = slice->filterLow(), digHigh = slice->filterHigh();
    if (!setDiagnosticMode(o.mode)) { return; }
    spin(500);

    QJsonObject m{
        {QStringLiteral("cwWidthHz"), cwHigh - cwLow},
        {QStringLiteral("diguWidthHz"), digHigh - digLow},
        {QStringLiteral("cwPassband"), QStringLiteral("%1..%2").arg(cwLow).arg(cwHigh)},
        {QStringLiteral("diguPassband"), QStringLiteral("%1..%2").arg(digLow).arg(digHigh)},
    };

    QString concern;
    if (digHigh - digLow <= cwHigh - cwLow)
        concern = QStringLiteral(
            "the passband did not widen moving from CW to DIGU — it looks sticky. "
            "A radio that owns its DSP gets no mode echo to heal this, so the "
            "backend must supply a per-mode default passband and apply it AFTER "
            "the mode");

    record(QStringLiteral("passband-after-mode-change"),
           QStringLiteral("The passband follows a mode change"),
           m,
           QStringLiteral(
               "CW then DIGU is the ordering that exposed this: the narrow window "
               "survived into a wide mode and the decoder saw nothing."),
           concern,
           QStringLiteral("mode map"));
}

void RadioCertification::stagePreconditions()
{
    const bool connected = m_radio && m_radio->isConnected();
    const bool canTx = m_radio && m_radio->backendCanTransmit();
    QJsonObject m{
        {QStringLiteral("connected"), connected},
        {QStringLiteral("family"), m_radio ? m_radio->family() : QString()},
        {QStringLiteral("canTransmit"), canTx},
        {QStringLiteral("hostModulation"),
         m_radio ? m_radio->transmitModel().hostModulation() : false},
        {QStringLiteral("micSelection"),
         m_radio ? m_radio->transmitModel().micSelection() : QString()},
        {QStringLiteral("txAudioStreaming"), m_audio && m_audio->isTxStreaming()},
    };

    QString concern;
    if (!connected)
        concern = QStringLiteral("not connected — nothing below this will mean anything");
    else if (!canTx)
        concern = QStringLiteral("transmit unavailable; the backend reports RX-only");
    else if (m_audio && !m_audio->isTxStreaming())
        concern = QStringLiteral(
            "TX audio capture is NOT running. On a host-modulating backend this "
            "silences the microphone AND the test tone, because the tone is "
            "injected inside the mic callback — the radio will key and transmit "
            "nothing");

    record(QStringLiteral("preconditions"),
           QStringLiteral("Backend, transmit gate and audio capture"),
           m,
           QStringLiteral("What the app believes about itself before any key."),
           concern,
           QStringLiteral("preconditions"));
}

void RadioCertification::stageControlPlane(const Options& o)
{
    if (!m_radio)
        return;
    const QPointer<SliceModel> slice(diagnosticSlice());
    if (slice) {
        setDiagnosticMode(o.mode);
        if (m_sliceRun) { m_sliceRun->confirmedSimplex = false; }
        setDiagnosticFrequency(o.frequencyMhz);
    }
    spin(1500);
    // Outside FM the radio may publish direction only once every twelve
    // seconds. A local simplex setter is optimistic and cannot admit a key.
    if (m_sliceRun && m_sliceRun->requireSimplex) {
        for (int i = 0; i < 125 && !m_sliceRun->confirmedSimplex
             && !m_sliceRun->duplexSuperseded && interruption().isEmpty(); ++i) {
            spin(100);
        }
    }

    const bool current = slice && diagnosticSlice() == slice.data();
    const double readbackMhz = current ? slice->frequency() : 0.0;
    const QString readbackMode = current ? slice->mode() : QString();
    QJsonObject m{
        {QStringLiteral("requestedMhz"), o.frequencyMhz},
        {QStringLiteral("readbackMhz"), readbackMhz},
        {QStringLiteral("requestedMode"), o.mode},
        {QStringLiteral("readbackMode"), readbackMode},
    };

    QString concern;
    if (std::fabs(readbackMhz - o.frequencyMhz) > 1e-6)
        concern = QStringLiteral(
            "the slice did not take the requested frequency; everything after "
            "this is measuring an unknown frequency");
    else if (readbackMode.compare(o.mode, Qt::CaseInsensitive) != 0)
        concern = QStringLiteral("the slice did not take the requested mode");

    record(QStringLiteral("control-plane"),
           QStringLiteral("Frequency and mode readback"),
           m,
           QStringLiteral(
               "Readback only proves the MODEL agrees. A radio that reports no "
               "VFO cannot be asked what it is really tuned to, so the app is "
               "authoritative and anything it fails to push is inherited from "
               "the previous session — that is how a VFO once read 10 MHz while "
               "the radio transmitted on 14."),
           concern,
           QStringLiteral("connect-time state"));
}

void RadioCertification::stageDspLiveness(const Options& o)
{
    if (!m_audio)
        return;
    // A known tone through the REAL audio path — the same entry the microphone
    // and the TONE button use — so this measures the chain, not a shortcut.
    if (auto* tone = m_audio->clientTxTestTone()) {
        tone->setFrequencyHz(1000.0f);
        tone->setLevelDb(-20.0f);
        tone->setEnabled(true);
    }
    QElapsedTimer keyWindow;
    keyWindow.start();
    const bool keyConfirmed = keyViaOperatorPath(true);
    spin(o.settleMs);
    QJsonObject meters = meterSnapshot();
    const qint64 elapsedMs = keyWindow.elapsed();
    const bool keyedAtSample = keyConfirmed && keyedNow();
    keyViaOperatorPath(false);
    if (auto* tone = m_audio->clientTxTestTone())
        tone->setEnabled(false);
    spin(800);

    const QJsonValue micPeak = meters.value(QStringLiteral("micPeakDbfs"));
    const qint64 ageMs = meters.value(QStringLiteral("micPeakDbfsAgeMs")).toInteger(-1);
    meters[QStringLiteral("keyConfirmed")] = keyConfirmed;
    QString concern;
    if (!keyedAtSample || !micPeak.isDouble() || ageMs < 0 || ageMs >= elapsedMs
        || meters.value(QStringLiteral("micPeakDbfsStale")).toBool()) {
        meters[QStringLiteral("micPeakDbfs")] = QJsonValue::Null;
        concern = keyedAtSample
            ? QStringLiteral("INCONCLUSIVE — no fresh TX:MICPEAK sample during this key")
            : QStringLiteral("INCONCLUSIVE — the transmitter was not keyed at the measurement");
    } else if (micPeak.toDouble() <= -139.0) {
        concern = QStringLiteral("TX:MICPEAK stayed at its floor during the keyed test tone; "
                                 "check the input route and TX audio capture");
    }

    record(QStringLiteral("dsp-liveness"),
           QStringLiteral("Audio reaches the modulator"),
           meters,
           QStringLiteral(
               "Mic peak is measured pre-ALC, so it reports the level actually "
               "arriving rather than the ALC's success."),
           concern,
           QStringLiteral("preconditions"));
}

void RadioCertification::stageRf(const Options& o)
{
    if (!m_audio)
        return;
    const QJsonObject idle = meterSnapshot();

    if (auto* tone = m_audio->clientTxTestTone()) {
        tone->setFrequencyHz(1000.0f);
        tone->setLevelDb(static_cast<float>(o.rfStimulusDbfs));
        tone->setEnabled(true);
    }
    const bool keyedOk = keyViaOperatorPath(true);
    spin(o.settleMs);
    const QJsonObject keyed = meterSnapshot();
    // The backend's SWR gate, read INSIDE this key: its clears count is per
    // over, so after unkey it would describe nothing. The drive is read here
    // too, because the run may have clamped it and restores it on exit.
    const SwrGateReading gate = keyedOk ? readSwrGate() : SwrGateReading{};
    const int keyedDrive = m_radio ? m_radio->transmitModel().rfPower() : -1;
    // This stage transmits a tone, so its keyed window is evidence for the
    // meters phase's keyed-RF precondition in an `all` run. The carrier-
    // suppression stage deliberately keys into silence and is NOT instrumented
    // for the same reason: a window that is supposed to produce no RF must not
    // be counted as one that failed to.
    if (keyedOk)
        observeKeyedRf();
    keyViaOperatorPath(false);
    if (auto* tone = m_audio->clientTxTestTone())
        tone->setEnabled(false);
    spin(1200);
    const QJsonObject after = meterSnapshot();

    // A missing or stale meter is not missing RF: meters are not yet validated
    // here, so conclusions from them are labelled meterDependent and worded about
    // the meter. swrStale and stale PA temperature are excluded, or a leftover
    // value would fake a healthy SWR path or a 0.0 temperature rise.
    const bool haveSwr = keyed.contains(QStringLiteral("swr"))
                      && !keyed.contains(QStringLiteral("swrStale"));
    const bool haveTemp = idle.contains(QStringLiteral("paTempC"))
                       && keyed.contains(QStringLiteral("paTempC"))
                       && !keyed.contains(QStringLiteral("paTempCStale"))
                       && !idle.contains(QStringLiteral("paTempCStale"));
    const double tempIdle = idle.value(QStringLiteral("paTempC")).toDouble();
    const double tempKeyed = keyed.value(QStringLiteral("paTempC")).toDouble();
    QJsonObject m{
        {QStringLiteral("idle"), idle},
        {QStringLiteral("keyed"), keyed},
        {QStringLiteral("afterUnkey"), after},
        {QStringLiteral("swrAvailable"), haveSwr},
        {QStringLiteral("paTempAvailable"), haveTemp},
        {QStringLiteral("stimulusToneDbfs"), o.rfStimulusDbfs},
        {QStringLiteral("drivePercentWhileKeyed"),
         keyedOk && keyedDrive >= 0 ? QJsonValue(keyedDrive) : QJsonValue()},
        // Null where the backend publishes no such key, which is not a cleared gate.
        {QStringLiteral("backendSwrGate"), QJsonObject{
            {QStringLiteral("counts"),
             gate.gateCounts >= 0 ? QJsonValue(gate.gateCounts) : QJsonValue()},
            {QStringLiteral("clearsThisKey"),
             gate.clearsThisOver >= 0 ? QJsonValue(gate.clearsThisOver) : QJsonValue()},
            {QStringLiteral("forwardPeakCounts"),
             gate.peakCounts >= 0 ? QJsonValue(gate.peakCounts) : QJsonValue()}}},
    };
    if (haveTemp)
        m[QStringLiteral("paTempRiseC")] = tempKeyed - tempIdle;

    const SwrAtKey swrAtKey =
        classifySwrAtKey(haveSwr, gate, keyedDrive, o.rfStimulusDbfs);
    m[QStringLiteral("swrResult")] = swrAtKey.result;

    QString concern;
    bool meterDependent = false;
    if (!haveSwr) {
        concern = swrAtKey.concern;
        meterDependent = true;
    } else if (!haveTemp) {
        concern = QStringLiteral(
            "METER-DEPENDENT: no PA temperature meter on this radio, so "
            "dissipation could not be checked. Every other reading here can be "
            "faked by a wiring error; this was the one that could not");
        meterDependent = true;
    } else if (tempKeyed - tempIdle < 0.2) {
        concern = QStringLiteral(
            "PA temperature did not rise. A wiring error can fake every other "
            "reading here; dissipation is the one that cannot be faked");
        meterDependent = true;
    }

    record(QStringLiteral("rf"),
           QStringLiteral("The radio actually produces RF"),
           m,
           QStringLiteral(
               "SWR is meaningful uncalibrated because it is a ratio from one "
               "converter. Absolute power is NOT reported: raw counts dressed up "
               "as watts would be a confident lie."),
           concern,
           QStringLiteral("RF output"),
           meterDependent);
}

void RadioCertification::stageSideband(const Options& o)
{
    if (!m_audio || !m_radio || !o.includeAudioProbe)
        return;

    if (!m_radio->backendCanTransmit()) {
        record(QStringLiteral("sideband"), QStringLiteral("Transmit/receive sideband agreement"),
               {}, QStringLiteral("This backend cannot transmit."),
               QStringLiteral("INCONCLUSIVE — transmit is unavailable"),
               QStringLiteral("TX/RX sideband agreement"));
        return;
    }

    // Icom's 16 45 selects the radio's MONI audio. A tone at the output
    // tap cannot distinguish that path from an independently tuned receiver.
    if (m_radio->family() == QLatin1String("icom")) {
        record(QStringLiteral("sideband"), QStringLiteral("Transmit/receive sideband agreement"),
               QJsonObject{{QStringLiteral("txRxSidebandAgree"), QJsonValue::Null}},
               QStringLiteral("Icom routes transmitter monitor audio to this capture."),
               QStringLiteral("INCONCLUSIVE — use a separate receiver to verify transmitted sideband"),
               QStringLiteral("TX/RX sideband agreement"));
        return;
    }

    // Sideband check: demodulate our own transmission. A 1 kHz USB tone received
    // in USB must return 1 kHz; an inverted TX lands in LSB instead. The
    // panadapter can't answer this (raw wire order agrees with the transmitter by
    // construction); the demodulator's RX conjugation and WDSP sideband selection
    // are an independent path.
    const RadioControlSession session = m_radio->controlSession();
    // Full power overloads the receiver during a self-demodulation capture.
    const int restorePower = m_radio->transmitModel().rfPower();
    const int probeCeiling = o.maxRfPowerPercent >= 0
        ? std::min(o.maxRfPowerPercent, kSidebandProbePowerPercent) : kSidebandProbePowerPercent;
    const int probePower = std::min(restorePower, probeCeiling);
    bool reducedPower = false;
    bool monitorRequested = false;
    const auto restore = qScopeGuard([this, session, restorePower, probePower, &reducedPower, &monitorRequested] {
        keyViaOperatorPath(false);
        if (monitorRequested && m_radio && m_radio->controlSessionCurrent(session)) {
            m_radio->setTxAudioMonitor(false);
        }
        if (reducedPower) { restoreRfPower(session, probePower, restorePower); }
        if (m_audio) {
            if (auto* t = m_audio->clientTxTestTone())
                t->setEnabled(false);
        }
    });
    if (!m_radio || !m_radio->controlSessionCurrent(session) || !interruption().isEmpty()
        || (m_sliceRun && m_sliceRun->powerChangedExternally)) {
        record(QStringLiteral("sideband"), QStringLiteral("Transmit/receive sideband agreement"),
               {{QStringLiteral("keyConfirmed"), false}},
               QStringLiteral("Monitor and probe power left unchanged."),
               QStringLiteral("INCONCLUSIVE — slice, session or drive no longer held"));
        return;
    }
    monitorRequested = true;
    m_radio->setTxAudioMonitor(true);
    if (!m_radio || !m_radio->controlSessionCurrent(session)) { return; }
    if (probePower != restorePower) {
        reducedPower = true;
        setDiagnosticPower(probePower);
    }
    spin(600);
    if (!m_radio || !m_audio || !m_radio->controlSessionCurrent(session)) { return; }

    // Each capture reports the rate it ACTUALLY saw, in its own out-parameter.
    // See the block below the captures for why this is not a constant.
    double sameFs = 0.0, oppFs = 0.0;
    // Armed BEFORE the key: with no capture there is nothing to measure, so
    // the stage does not transmit at all.
    QString captureError;
    // A refused key leaves both legs unkeyed receive audio. The second leg is
    // not keyed after the first refusal: the answer is already INCONCLUSIVE.
    bool keyRefused = false;
    auto capture = [&](const QString& mode, double& fsOut) -> std::vector<float> {
        if (!captureError.isEmpty() || keyRefused)
            return {};
        if (!setDiagnosticMode(mode)) {
            captureError = QStringLiteral("The diagnostic slice or mode is unavailable.");
            return {};
        }
        spin(900);
        if (!armCapture(o.settleMs + 500, QStringList{QStringLiteral("output")},
                        &captureError)) {
            return {};
        }
        if (!keyViaOperatorPath(true))
            keyRefused = true;
        spin(o.settleMs);
        keyViaOperatorPath(false);
        m_audio->stopAutomationAudioCapture();
        spin(400);

        // Pull the captured PCM back out and flatten to mono.
        const QJsonObject snap = m_audio->automationAudioCaptureSnapshot(true);
        std::vector<float> mono;
        for (const QJsonValue& cv : snap.value(QStringLiteral("chunks")).toArray()) {
            const QJsonObject c = cv.toObject();
            const int ch = std::max(1, c.value(QStringLiteral("channels")).toInt(1));
            fsOut = c.value(QStringLiteral("sampleRate")).toDouble(fsOut);
            const QByteArray pcm = QByteArray::fromBase64(
                c.value(QStringLiteral("pcmBase64")).toString().toLatin1());
            const auto* f = reinterpret_cast<const float*>(pcm.constData());
            const int frames = static_cast<int>(pcm.size() / sizeof(float)) / ch;
            for (int n = 0; n < frames; ++n)
                mono.push_back(f[n * ch]);
        }
        return mono;
    };

    if (auto* tone = m_audio->clientTxTestTone()) {
        tone->setFrequencyHz(1000.0f);
        tone->setLevelDb(-20.0f);
        tone->setEnabled(true);
    }

    const std::vector<float> sameSb = capture(o.mode, sameFs);
    const QString oppositeMode = o.mode.compare(QStringLiteral("LSB"),
                                                Qt::CaseInsensitive) == 0
                                     ? QStringLiteral("USB") : QStringLiteral("LSB");
    const std::vector<float> oppSb = capture(oppositeMode, oppFs);

    // Power, monitor, key and tone are all handled by the scope guard above.
    setDiagnosticMode(o.mode);

    if (!captureError.isEmpty()) {
        record(QStringLiteral("sideband"),
               QStringLiteral("Transmit/receive sideband AGREEMENT — not absolute correctness"),
               QJsonObject{{QStringLiteral("transmitMode"), o.mode},
                           {QStringLiteral("captureError"), captureError}},
               QStringLiteral("The receive-audio capture this stage measures with "
                              "could not be started, and no leg is keyed without one."),
               captureUnavailableConcern(captureError),
               QStringLiteral("TX/RX sideband agreement"));
        return;
    }
    if (keyRefused) {
        record(QStringLiteral("sideband"),
               QStringLiteral("Transmit/receive sideband AGREEMENT — not absolute correctness"),
               QJsonObject{{QStringLiteral("transmitMode"), o.mode},
                           {QStringLiteral("keyConfirmed"), false}},
               QStringLiteral("A key was refused, so no leg was measured while "
                              "transmitting."),
               QStringLiteral("INCONCLUSIVE — the key was refused, so the captures are "
                              "unkeyed receive audio; they say nothing about sideband "
                              "agreement"),
               QStringLiteral("TX/RX sideband agreement"));
        return;
    }

    // Take the rate from the capture: the "output" tap runs at
    // the audio device rate, not AudioEngine::DEFAULT_SAMPLE_RATE, and a wrong
    // rate probes the wrong frequency (1 kHz at an assumed 24 kHz on a 48 kHz
    // device reads 2 kHz). The rate is reported, and differing rates between the
    // two captures are a concern in their own right.
    const double fs = sameFs > 0.0 ? sameFs
                    : (oppFs > 0.0 ? oppFs : AudioEngine::DEFAULT_SAMPLE_RATE);
    const bool rateAssumed  = sameFs <= 0.0 && oppFs <= 0.0;
    const bool rateMismatch = sameFs > 0.0 && oppFs > 0.0
                           && std::fabs(sameFs - oppFs) > 1.0;

    const double sameTone = tonePower(sameSb, 1000.0, sameFs > 0.0 ? sameFs : fs);
    const double oppTone  = tonePower(oppSb, 1000.0, oppFs > 0.0 ? oppFs : fs);
    const double sameAll  = rms(sameSb);
    const double oppAll   = rms(oppSb);

    const bool saturated = db(std::max(sameAll, oppAll)) > -3.0;

    // THE DISCRIMINATOR IS ABSOLUTE LEVEL IN EACH LEG, NOT THE DIFFERENCE.
    //
    // See the observation text below for the full reasoning. In short: both legs
    // are matched TX/RX pairs, so a correct transmitter recovers the tone in
    // BOTH and an inverted one recovers it in NEITHER. Comparing the two legs
    // against each other measured noise; comparing each against the floor
    // measures whether the transmitter and the demodulator agree.
    const bool recoveredMatched  = db(sameTone) > kRecoveredFloorDb;
    const bool recoveredOpposite = db(oppTone) > kRecoveredFloorDb;

    QJsonObject m{
        {QStringLiteral("transmitMode"), o.mode},
        {QStringLiteral("sampleRateHz"), fs},
        {QStringLiteral("sampleRateAssumed"), rateAssumed},
        {QStringLiteral("recoveredToneFloorDb"), kRecoveredFloorDb},
        {QStringLiteral("recoveredMatched"), recoveredMatched},
        {QStringLiteral("recoveredOpposite"), recoveredOpposite},
        {QStringLiteral("txRxSidebandAgree"), recoveredMatched && recoveredOpposite},
        // Retained as evidence, but NOT a verdict input — see the observation.
        {QStringLiteral("legsAreMatchedPairsNotOpposites"), true},
        {QStringLiteral("demodMatched"), QJsonObject{
            {QStringLiteral("mode"), o.mode},
            {QStringLiteral("sampleRateHz"), sameFs},
            {QStringLiteral("tone1kDb"), db(sameTone)},
            {QStringLiteral("overallRmsDb"), db(sameAll)},
            {QStringLiteral("frames"), static_cast<int>(sameSb.size())}}},
        {QStringLiteral("demodOpposite"), QJsonObject{
            {QStringLiteral("mode"), oppositeMode},
            {QStringLiteral("sampleRateHz"), oppFs},
            {QStringLiteral("tone1kDb"), db(oppTone)},
            {QStringLiteral("overallRmsDb"), db(oppAll)},
            {QStringLiteral("frames"), static_cast<int>(oppSb.size())}}},
        {QStringLiteral("matchedMinusOppositeDb"), db(sameTone) - db(oppTone)},
        {QStringLiteral("receiverSaturated"), saturated},
    };

    // Saturation check first: our own TX over a few inches of coax overloads the
    // receiver (measured +7.3 dBFS) and makes the sidebands read alike. An
    // overloaded measurement must decline to answer, not report inversion.
    QString concern;
    if (sameSb.empty() || oppSb.empty()) {
        concern = QStringLiteral(
            "no receive audio captured while transmitting. The TX audio monitor "
            "may not be implemented for this backend, in which case this stage "
            "cannot run and the sideband must be checked against a second receiver");
    } else if (rateMismatch) {
        concern = QStringLiteral(
            "INCONCLUSIVE — the two captures reported different sample rates "
            "(%1 Hz and %2 Hz). Two buffers measured at different rates are not a "
            "sideband comparison, so no verdict can be drawn")
            .arg(sameFs, 0, 'f', 0).arg(oppFs, 0, 'f', 0);
    } else if (rateAssumed) {
        concern = QStringLiteral(
            "INCONCLUSIVE — no capture reported a sample rate, so the correlator "
            "fell back to the assumed %1 Hz. An assumed rate causes "
            "the probe to land on the wrong frequency and both sidebands "
            "read the noise floor, which looks exactly like an inverted sideband")
            .arg(fs, 0, 'f', 0);
    } else if (saturated) {
        concern = QStringLiteral(
            "INCONCLUSIVE — the receiver is still saturated by our own "
            "transmission (overall RMS at or above -3 dBFS) even with the drive "
            "reduced for this stage. Both sidebands read alike when the front end "
            "is overloaded, so no verdict can be drawn. Lower "
            "kSidebandProbePowerPercent further, add attenuation, or check the "
            "sideband against a second receiver");
    } else if (!recoveredMatched && !recoveredOpposite) {
        concern = QStringLiteral(
            "TRANSMIT AND RECEIVE DISAGREE ABOUT SIDEBAND. Neither leg recovered "
            "the tone (%1 dB and %2 dB, floor at %3 dB). Because setting the "
            "slice mode moves BOTH chains together, a leg goes silent only when "
            "the transmitter puts the tone on the side the demodulator is not "
            "listening to — which is what a missing conjugation of the transmit "
            "IQ looks like")
            .arg(db(sameTone), 0, 'f', 1).arg(db(oppTone), 0, 'f', 1)
            .arg(kRecoveredFloorDb, 0, 'f', 0);
    } else if (recoveredMatched != recoveredOpposite) {
        concern = QStringLiteral(
            "ASYMMETRIC — one sideband recovered the tone and the other did not "
            "(%1: %2 dB, %3: %4 dB). Both should behave alike when TX and RX move "
            "together. Suspect a mode whose transmit passband is not the mirror "
            "of its receive passband")
            .arg(o.mode).arg(db(sameTone), 0, 'f', 1)
            .arg(oppositeMode).arg(db(oppTone), 0, 'f', 1);
    }

    record(QStringLiteral("sideband"),
           QStringLiteral("Transmit/receive sideband AGREEMENT — not absolute correctness"),
           m,
           QStringLiteral(
               "WHAT THIS CAN AND CANNOT SEE. Setting the slice mode drives the "
               "transmit chain and the receive chain together (Hl2Backend::"
               "setSliceMode: 'the transmit sideband follows the slice'), so both "
               "legs here are matched pairs — TX-USB/RX-USB and TX-LSB/RX-LSB — "
               "and the older matched-versus-opposite COMPARISON could not "
               "discriminate anything: with the transmitter correct both legs "
               "recover the tone, and with it inverted both go silent. The "
               "difference between them was noise either way.\n\n"
               "What IS observable is the absolute level in both legs, and it "
               "answers a real question: do the transmitter and the demodulator "
               "agree about which side of the carrier a sideband is on. A "
               "transmit-only inversion silences both.\n\n"
               "A SHARED inversion — both chains wrong in the same direction — is "
               "invisible here BY CONSTRUCTION: this check was built to catch "
               "convention errors and still shares a convention with its subject. "
               "Only an unrelated receiver settles it, and that check is listed in "
               "manualChecks."),
           concern,
           QStringLiteral("a shared convention cannot self-check"));
}

void RadioCertification::stageCarrierSuppression(const Options& o)
{
    if (!m_audio)
        return;
    // SSB has no carrier: keying with no audio should give ~no RF; anything
    // substantial is modulator DC offset. Mic gain goes to zero because the ALC
    // lifts room noise into real modulation otherwise.
    const int restoreGain = m_audio->pcMicGain();
    m_audio->setPcMicGain(0);
    spin(600);
    QElapsedTimer keyWindow;
    keyWindow.start();
    const bool keyConfirmed = keyViaOperatorPath(true);
    spin(o.settleMs);
    const QJsonObject keyedSilent = meterSnapshot();
    const QJsonObject gauges = renderedSnapshot();
    const qint64 powerAgeMs = gauges.value(QStringLiteral("fwdPowerAgeMs")).toInteger(-1);
    const bool havePower = keyConfirmed && keyedNow() && powerAgeMs >= 0
        && powerAgeMs < keyWindow.elapsed() && gauges.value(QStringLiteral("fwdPowerLive")).toBool();
    const QJsonValue watts = havePower ? gauges.value(QStringLiteral("fwdPowerWatts")) : QJsonValue();
    keyViaOperatorPath(false);
    if (m_audio)
        m_audio->setPcMicGain(restoreGain);
    spin(800);

    QJsonObject m{{QStringLiteral("keyedWithNoAudio"), keyedSilent},
                  {QStringLiteral("keyConfirmed"), keyConfirmed},
                  {QStringLiteral("fwdPowerWatts"), watts},
                  {QStringLiteral("fwdPowerAgeMs"), powerAgeMs},
                  {QStringLiteral("micGainDuringTest"), 0},
                  {QStringLiteral("micGainRestoredTo"), restoreGain}};
    QString concern;
    if (!watts.isDouble()) {
        concern = QStringLiteral("INCONCLUSIVE — no fresh keyed forward-power measurement");
    } else if (watts.toDouble() > kKeyedRfFloorWatts) {
        concern = QStringLiteral("the forward-power meter reads %1 W with PC microphone "
                                 "gain at zero; verify the active modulation source and RF output")
                      .arg(watts.toDouble(), 0, 'g', 4);
    }

    record(QStringLiteral("carrier-suppression"),
           QStringLiteral("Keyed with no audio produces no carrier"),
           m,
           QStringLiteral(
               "Forward power is sampled at the end of the silent key. The radio meter's "
               "resolution limits the residual carrier it can detect."),
           concern,
           QStringLiteral("queue flush on unkey"));
}

void RadioCertification::stageLifecycle(const Options&)
{
    if (!m_audio || !m_radio)
        return;

    // Receive audio must be silent DURING transmit and must not burst afterwards.
    // Muting only the output is not enough: the demodulator keeps running on our
    // own signal, its filters fill, and the backlog drains on unkey — heard as
    // the tail of a transmission playing back after it ended.
    const QString title = QStringLiteral("Receive muting across the transmit cycle");
    const QString observation = QStringLiteral(
        "The output tap may continue delivering silent PCM during transmit. "
        "The peak across all channels shows whether those samples contained a signal.");
    const QString reference = QStringLiteral("RX mute at the demodulator");
    const QStringList output{QStringLiteral("output")};

    // A missing stream and a muted stream look alike without a working RX baseline.
    QString captureError;
    if (!armCapture(1200, output, &captureError)) {
        record(QStringLiteral("lifecycle"), title,
               QJsonObject{{QStringLiteral("captureError"), captureError}},
               observation, captureUnavailableConcern(captureError), reference);
        return;
    }
    spin(1400);
    const QJsonObject before = m_audio ? m_audio->automationAudioCaptureSnapshot(false) : QJsonObject{};
    const auto bytes = [](const QJsonObject& o) {
        return o.value(QStringLiteral("capturedBytes")).toInt();
    };
    // With no receive audio to begin with, zero bytes during transmit would
    // prove nothing, so the stage does not key.
    if (bytes(before) == 0) {
        record(QStringLiteral("lifecycle"), title,
               QJsonObject{{QStringLiteral("rxBytesBeforeKey"), 0}},
               observation,
               QStringLiteral(
                   "INCONCLUSIVE — the capture armed but returned no audio before "
                   "the key, which is a missing receive-audio path, not a muted "
                   "one. The stage did not key"),
               reference);
        return;
    }

    const bool keyed = keyViaOperatorPath(true);
    if (!keyed) {
        // m_keyInput may have started before the radio declined.
        keyViaOperatorPath(false);
        record(QStringLiteral("lifecycle"), title,
               QJsonObject{{QStringLiteral("rxBytesBeforeKey"), bytes(before)},
                           {QStringLiteral("keyConfirmed"), false}},
               observation,
               QStringLiteral("INCONCLUSIVE — the key was refused, so no window was "
                              "taken during transmit and this says nothing about muting"),
               reference);
        return;
    }
    spin(600);
    const bool duringArmed = armCapture(1200, output, &captureError);
    spin(duringArmed ? 1400 : 0);
    keyViaOperatorPath(false);
    const QJsonObject during = m_audio ? m_audio->automationAudioCaptureSnapshot(true) : QJsonObject{};
    double peak = 0.0;
    for (const QJsonValue& chunk : during.value(QStringLiteral("chunks")).toArray()) {
        const QByteArray pcm = QByteArray::fromBase64(
            chunk.toObject().value(QStringLiteral("pcmBase64")).toString().toLatin1());
        const auto* samples = reinterpret_cast<const float*>(pcm.constData());
        for (qsizetype i = 0; i < pcm.size() / qsizetype(sizeof(float)); ++i) {
            peak = std::max(peak, std::abs(static_cast<double>(samples[i])));
        }
    }

    const bool afterArmed = duringArmed && armCapture(1200, output, &captureError);
    spin(afterArmed ? 1400 : 0);
    const QJsonObject afterUnkey = m_audio ? m_audio->automationAudioCaptureSnapshot(false) : QJsonObject{};

    QJsonObject m{
        {QStringLiteral("rxBytesBeforeKey"), bytes(before)},
        {QStringLiteral("rxBytesDuringTx"), duringArmed ? QJsonValue(bytes(during)) : QJsonValue()},
        {QStringLiteral("rxPeakDuringTx"), duringArmed && bytes(during) > 0
             ? QJsonValue(peak) : QJsonValue()},
        {QStringLiteral("rxBytesAfterUnkey"),
         afterArmed ? QJsonValue(bytes(afterUnkey)) : QJsonValue()},
        {QStringLiteral("keyConfirmed"), true},
    };

    QString concern;
    if (!duringArmed || !afterArmed) {
        m[QStringLiteral("captureError")] = captureError;
        concern = captureUnavailableConcern(captureError);
    } else if (bytes(afterUnkey) == 0) {
        concern = QStringLiteral(
            "receive audio did not resume after unkey");
    } else if (peak > 0.0) {
        concern = QStringLiteral("output samples peaked at %1 dBFS during transmit; "
                                 "check RX muting and monitor routing")
                      .arg(db(peak), 0, 'f', 1);
    }

    record(QStringLiteral("lifecycle"), title, m, observation, concern, reference);
}

std::optional<RadioCertification::LingeringDuplex>
RadioCertification::clearLingeringDuplex(SliceModel* slice, bool duplexMovesTx)
{
    if (!slice || !duplexMovesTx) {
        return std::nullopt;
    }
    const QString direction = slice->repeaterOffsetDir();
    if (direction != QLatin1String("up") && direction != QLatin1String("down")) {
        return std::nullopt;
    }
    LingeringDuplex held{direction, slice->txOffsetFreq()};
    const QPointer<SliceModel> current(slice);
    slice->setRepeaterOffsetDir(QStringLiteral("simplex"));
    if (current && current->repeaterOffsetDir() == QLatin1String("simplex")) {
        current->setTxOffsetFreq(0.0);
    }
    qCInfo(lcAutomation).noquote()
        << "radiocert: repeater duplex" << direction
        << "requested simplex for the run";
    return held;
}

void RadioCertification::restoreLingeringDuplex(SliceModel* slice, const LingeringDuplex& held)
{
    if (!slice) {
        return;
    }
    const QPointer<SliceModel> current(slice);
    slice->setRepeaterOffsetDir(held.direction);
    if (current && current->repeaterOffsetDir() == held.direction) {
        current->setTxOffsetFreq(held.txOffsetMhz);
    }
}

void RadioCertification::setDiagnosticPower(int percent)
{
    if (m_sliceRun) {
        const QScopedValueRollback writing(m_sliceRun->writingPower, true);
        m_radio->transmitModel().setRfPower(percent);
    } else {
        m_radio->transmitModel().setRfPower(percent);
    }
}

void RadioCertification::restoreRfPower(const RadioControlSession& session,
                                         int probePower, int originalPower)
{
    if (originalPower < 0 || originalPower == probePower) { return; }
    if (!m_radio || !m_radio->controlSessionCurrent(session)
        || (m_sliceRun && m_sliceRun->powerChangedExternally)
        || m_radio->transmitModel().rfPower() != probePower) {
        qCInfo(lcAutomation) << "radiocert: RF power restore skipped because the session or setpoint changed";
        return;
    }
    setDiagnosticPower(originalPower);
}

QJsonObject RadioCertification::run(const Options& o)
{
    const bool all    = o.phase == Phase::All;
    const bool doTune = all || o.phase == Phase::Tune;
    const bool doRx   = all || o.phase == Phase::Rx;
    const bool doTx   = all || o.phase == Phase::Tx;
    const bool doMet  = all || o.phase == Phase::Meters;
    const RadioControlSession session = m_radio ? m_radio->controlSession() : RadioControlSession{};

    m_stages = QJsonArray{};
    beginSwrObservation();
    const auto stopObservingSwr = qScopeGuard([this] { QObject::disconnect(m_swrConnection); });
    // Per-run evidence, cleared with the stages it is reported beside. Carrying
    // a previous run's keyed-RF confirmation forward would make the second run
    // of a session inherit the first one's transmission.
    m_keyedFwdWattsMax = -1.0;
    m_keyedRfSamples = 0;
    m_keyedWindows = 0;
    m_fwdPowerMeterDefined = false;
    // Negative is "not measured", and that must be true at the start of a run
    // as well as when a backend declares no gate. Unreachable today — each
    // bridge request builds a fresh RadioCertification — but the sentinel's
    // meaning is stated in the header, so nothing should depend on the object
    // being new for it to hold.
    m_swrGateCounts = -1;
    m_swrGateClears = -1;
    m_keyedFwdCountsMax = -1;
    m_keyedDrivePercentMax = -1;
    m_renderedWhileKeyed = QJsonObject{};
    m_keyRefusals = 0;
    m_keyedSkipReason.clear();

    const auto meterTxSkipReason = [this]() -> QString {
        if (!m_radio || !m_radio->isConnected()) {
            return QStringLiteral("the radio is disconnected");
        }
        if (!m_radio->backendCanTransmit()) {
            return QStringLiteral("the backend is receive-only");
        }
        if (!m_txController || !m_txController->valid() || !m_txController->belongsTo(m_radio)) {
            return QStringLiteral("transmit is not authorized for this run");
        }
        return {};
    };
    // tx and all are gated on TX permission before run(), so their transmit
    // block skips on the backend's capability alone; any other refusal is counted.
    const auto txBlockSkipReason = [this]() -> QString {
        return m_radio && !m_radio->backendCanTransmit()
            ? QStringLiteral("the backend is receive-only") : QString();
    };
    // The neutral mode verb cannot select D2/D3 or recreate a hardware
    // DATA flag that the starting mode name does not represent. Both tune
    // and all include the mode sweep, so check before either run changes state.
    QString unsafeStart;
    if (const SliceModel* slice = diagnosticSlice(); doTune && slice && slice->hardwareDataMode()) {
        const int level = *slice->hardwareDataMode();
        const QString mode = slice->receiveObservation().mode.value_or(QString());
        const bool data = isNativeDataFlagMode(mode);
        if (mode.isEmpty() || mode != slice->mode() || level != (data ? 1 : 0)) {
            unsafeStart = QStringLiteral("Cannot restore the starting %1 hardware DATA level %2 with a mode request.")
                              .arg(mode).arg(level);
        }
    }
    if (doTune && unsafeStart.isEmpty() && keyedNow()) {
        unsafeStart = QStringLiteral("The transmitter is keyed. Run this again while receiving.");
    }
    const QString initialSkipReason = !unsafeStart.isEmpty() ? unsafeStart
        : o.phase == Phase::Meters ? meterTxSkipReason()
        : o.phase == Phase::Tx || o.phase == Phase::All ? txBlockSkipReason()
        : QString();
    // Nothing in a run that skips from the start can key, so it needs no TX setup.
    const bool useTxSetup = initialSkipReason.isEmpty();

    SliceRunState state;
    const QScopedValueRollback trackSlice(m_sliceRun, &state);
    QObject sliceObserver;
    if (m_radio) {
        state.ceiling = o.maxRfPowerPercent;
        QObject::connect(&m_radio->transmitModel(), &TransmitModel::rfPowerCommandIssued,
                         &sliceObserver, [&] {
            if (!state.writingPower) { state.powerChangedExternally = true; }
        });
        state.session = m_radio->controlSession();
        state.slice = m_radio->slice(0);
    }
    if (state.slice) {
        state.originalFrequency = state.slice->frequency();
        state.ownedFrequencies.push_back(state.originalFrequency);
        state.originalMode = state.slice->mode();
        QObject::connect(state.slice, &SliceModel::frequencyChanged, &sliceObserver, [&](double mhz) {
            if (!state.owns(mhz)) { state.frequencyChangedExternally = true; }
        });
        QObject::connect(state.slice, &SliceModel::frequencyCommandIssued, &sliceObserver, [&](double mhz) {
            if (!state.writingFrequency || std::abs(mhz - *state.requestedFrequency) > 1e-6) {
                state.frequencyChangedExternally = true;
            }
        });
        QObject::connect(state.slice, &SliceModel::modeChangeRequested, &sliceObserver, [&](const QString& mode) {
            if (!state.writingMode || mode.compare(state.commandedMode, Qt::CaseInsensitive) != 0) {
                state.modeChangedExternally = true;
            }
        });
        QObject::connect(state.slice, &SliceModel::receiveModeReported, &sliceObserver,
                         [&, lastReport = state.slice->receiveReportCounts().mode]() mutable {
            if (!state.slice || state.slice->receiveReportCounts().mode == lastReport) { return; }
            lastReport = state.slice->receiveReportCounts().mode;
            const QString expected = state.requestedMode.value_or(state.originalMode);
            if (state.slice->mode().compare(expected, Qt::CaseInsensitive) == 0) {
                state.modeConfirmed = true;
            } else if (!state.requestedMode || state.modeConfirmed) {
                state.modeChangedExternally = true;
            } else {
                // Accept one canonical alias for the requested mode.
                state.requestedMode = state.slice->mode();
                state.modeConfirmed = true;
            }
        });
    }

    std::optional<LingeringDuplex> duplexToRestore;
    if (useTxSetup && (doTx || doMet) && diagnosticSlice()) {
        const auto caps = m_radio->backendCapabilities();
        state.requireSimplex = caps.vfoWideRepeaterDuplex.has_value();
        const bool fmStage = o.mode == QLatin1String("FM") || o.mode == QLatin1String("NFM");
        if (state.requireSimplex || (fmStage && caps.hasFmRepeaterOffset)) {
            QObject::connect(state.slice, &SliceModel::repeaterOffsetDirReported,
                             &sliceObserver, [&](const QString& direction) {
                state.confirmedSimplex = direction == QLatin1String("simplex");
                if (!state.confirmedSimplex) { state.duplexSuperseded = true; }
            });
            QObject::connect(state.slice, &SliceModel::fmRepeaterOffsetCommandIssued,
                             &sliceObserver, [&] { state.duplexSuperseded = true; });
            QObject::connect(state.slice, &SliceModel::fmRepeaterRecallCommandIssued,
                             &sliceObserver, [&] { state.duplexSuperseded = true; });
            const double originalOffset = state.slice->fmRepeaterOffsetFreq();
            QObject::connect(state.slice, &SliceModel::fmRepeaterOffsetFreqChanged,
                             &sliceObserver, [&, originalOffset](double mhz) {
                if (std::abs(originalOffset - mhz) > 1e-6) { state.duplexSuperseded = true; }
            });
            duplexToRestore = clearLingeringDuplex(state.slice, true);
            if (state.slice) {
                QObject::connect(state.slice, &SliceModel::repeaterOffsetDirCommandIssued,
                                 &sliceObserver, [&] { state.duplexSuperseded = true; });
            }
        }
    }

    // SILENCE QUINDAR FOR THE RUN.
    //
    // Two separate problems, one cause. The outro tone defers the real unkey
    // behind a QTimer, so "unkeyed" and "requestPttOff returned" are different
    // moments; and the intro tone is transmitted as audio, which lands straight
    // inside stage-carrier-suppression's assertion that nothing is being sent.
    // A diagnostic cannot measure a chain that is injecting its own audio into
    // it ("no audio" has to mean it).
    bool quindarWas = false;
    ClientQuindarTone* quindar = useTxSetup && m_audio ? m_audio->clientQuindarTone() : nullptr;
    if (quindar) {
        quindarWas = quindar->isEnabled();
        quindar->setEnabled(false);
    }

    // CLAMP RF POWER FOR THE WHOLE RUN, before any stage can key.
    //
    // The bridge's power ceiling is applied where a widget setpoint is written,
    // and this verb keys through its own path — so every keyed stage ran at
    // whatever RF power the operator had set, on the one verb that keys
    // repeatedly and unattended. That is the case the ceiling exists for.
    int powerToRestore = -1;
    if (useTxSetup && m_radio && o.maxRfPowerPercent >= 0) {
        auto& tx = m_radio->transmitModel();
        const int current = tx.rfPower();
        if ((doTx || doMet) && current > o.maxRfPowerPercent
            && m_radio->backendCanTransmit() && m_radio->controlSessionCurrent(session)) {
            powerToRestore = current;
            setDiagnosticPower(o.maxRfPowerPercent);
            qCInfo(lcAutomation).noquote()
                << "radiocert: RF power clamped" << current << "->"
                << o.maxRfPowerPercent << "for the run (automation ceiling)";
        }
    }

    // Always unkey before restoring controls. Allow per-band power recall
    // to settle on the original dial before checking the clamped setpoint.
    const auto cleanup = [&] {
        if (useTxSetup) {
            keyViaOperatorPath(false);
            if (m_audio) {
                if (auto* tone = m_audio->clientTxTestTone()) {
                    tone->setEnabled(false);
                }
            }
        }
        if (m_audio && quindar)
            quindar->setEnabled(quindarWas);
        restoreDiagnosticSlice();
        if ((powerToRestore >= 0 || duplexToRestore) && state.requestedFrequency) { spin(600); }
        if (duplexToRestore && interruption().isEmpty() && !state.duplexSuperseded
            && (!state.requireSimplex || state.confirmedSimplex)
            && state.slice->repeaterOffsetDir() == QLatin1String("simplex")
            && std::abs(state.slice->frequency() - state.originalFrequency) <= 1e-6
            && state.slice->mode().compare(state.originalMode, Qt::CaseInsensitive) == 0) {
            restoreLingeringDuplex(state.slice, *duplexToRestore);
        }
        if (powerToRestore >= 0) {
            if (!state.requestedFrequency || (diagnosticSlice() && !state.frequencyChangedExternally
                && std::abs(state.slice->frequency() - state.originalFrequency) <= 1e-6)) {
                restoreRfPower(session, o.maxRfPowerPercent, powerToRestore);
            }
        }
    };
    auto epilogue = qScopeGuard(cleanup);

    const auto recordSkipped = [this](const QString& id, const QString& title,
                                      const QString& reason) {
        m_stages.append(QJsonObject{
            {QStringLiteral("id"), id},
            {QStringLiteral("title"), title},
            {QStringLiteral("status"), QStringLiteral("skipped")},
            {QStringLiteral("observation"), reason},
            {QStringLiteral("measured"), QJsonObject{}},
        });
    };

    // RECEIVE FIRST WHEN BOTH ARE SELECTED, and not for tidiness. The wire's
    // handedness is ONE fact that both directions consume, and transmit cannot
    // be reasoned about until it is settled — a transmit result read before the
    // receive convention is known is a result about an unknown quantity.
    const auto measure = [&](const QString& id, auto stage) {
        const auto before = m_stages.size();
        (this->*stage)(o);
        if (before == m_stages.size() && !interruption().isEmpty()
            && (state.requestedMode || state.requestedFrequency)) {
            record(id, id, {}, QStringLiteral("Measurement interrupted."),
                   QStringLiteral("INCONCLUSIVE — ") + interruption());
        }
    };
    if (!unsafeStart.isEmpty()) {
        for (const QString& id : {QStringLiteral("mode-map"), QStringLiteral("passband-tuning"),
                                  QStringLiteral("squelch-mode-consistency"), QStringLiteral("tuning"),
                                  QStringLiteral("control-plane")}) {
            recordSkipped(id, id, unsafeStart);
        }
        stageModeContractAudit();
        if (all) {
            recordSkipped(QStringLiteral("rx"), QStringLiteral("Receive measurements"), unsafeStart);
            recordSkipped(QStringLiteral("meters"), QStringLiteral("Meter measurements"), unsafeStart);
        }
    } else if (doTune) {
        const QScopedValueRollback receiving(state.receiveOnly, true);
        stageModeMap();
        measure(QStringLiteral("passband-tuning"), &RadioCertification::stagePassbandTuning);
        measure(QStringLiteral("squelch-mode-consistency"), &RadioCertification::stageSquelchModeConsistency);
        stageModeContractAudit();
        measure(QStringLiteral("tuning"), &RadioCertification::stageTuning);
        // In an `all` run the transmit block re-runs this, because by then the
        // receive stages have moved the dial. Running it twice would file two
        // stages with the same id, so tune owns it when that block will not run it.
        if (!doTx || !useTxSetup)
            stageControlPlane(o);
        // Catch a key-down after the last stage's own check.
        keyedDuringReceiveStage();
    }

    // The operator is on the air. Everything after this retunes or keys.
    const bool stoppedByKey = state.keyedWhileReceiving;
    if (stoppedByKey) {
        const QString reason = interruption();
        if (doRx) { recordSkipped(QStringLiteral("rx"), QStringLiteral("Receive measurements"), reason); }
        if (doTx) { recordSkipped(QStringLiteral("tx"), QStringLiteral("Transmit measurements"), reason); }
        if (doMet) { recordSkipped(QStringLiteral("meters"), QStringLiteral("Meter measurements"), reason); }
    }

    if (doRx && unsafeStart.isEmpty() && !stoppedByKey) {
        measure(QStringLiteral("zero-shift"), &RadioCertification::stageZeroShift);
        measure(QStringLiteral("rx-sidebands"), &RadioCertification::stageRxSidebands);
        stageConsumerAgreement(o);
        measure(QStringLiteral("passband-after-mode-change"), &RadioCertification::stagePassbandAfterModeChange);
    }

    if (stoppedByKey) {
        // Reported above.
    } else if (doTx && useTxSetup) {
        // TX safety: re-establish the dial before anything keys. The RX stages park it
        // on the WWV reference carrier and restore only the mode, so keyed stages
        // would otherwise transmit out of band. Also gives
        // standalone `radiocert tx` a known frequency.
        stageControlPlane(o);
        stagePreconditions();
        stageDspLiveness(o);
        stageRf(o);
        stageCarrierSuppression(o);
        stageSideband(o);
        stageLifecycle(o);
    } else if (doTx) {
        // Every stage here keys, so none runs and none prepares a dial for one.
        const std::pair<QString, QString> keyedTxStages[] = {
            {QStringLiteral("dsp-liveness"), QStringLiteral("Audio reaches the modulator")},
            {QStringLiteral("rf"), QStringLiteral("The radio actually produces RF")},
            {QStringLiteral("carrier-suppression"),
             QStringLiteral("Keyed with no audio produces no carrier")},
            {QStringLiteral("sideband"),
             QStringLiteral("Transmit/receive sideband AGREEMENT — not absolute correctness")},
            {QStringLiteral("lifecycle"), QStringLiteral("Receive muting across the transmit cycle")},
        };
        for (const auto& [id, title] : keyedTxStages) {
            recordSkipped(id, title, initialSkipReason);
        }
    }

    if (doMet && unsafeStart.isEmpty() && !stoppedByKey) {
        // NON-KEYING INSTRUMENTS FIRST. They need no TX dial; the squelch stage
        // parks the dial on its carrier and puts it back before anything keys.
        stageControlDomain(o);
        stageFrontEndInterlock();
        measure(QStringLiteral("squelch-scale"), &RadioCertification::stageSquelchScale);

        // Standalone keyed meter tests need a known dial. The TX phase of
        // an all run has already established it.
        if (!doTx && useTxSetup && meterTxSkipReason().isEmpty()) {
            stageControlPlane(o);
            stagePreconditions();
        }

        // Each stage spins the event loop, so check the captured authorization
        // again before preparing the next stimulus.
        const auto keyedSkipReason = [&] {
            const QString reason = useTxSetup ? meterTxSkipReason() : initialSkipReason;
            if (!reason.isEmpty() && m_keyedSkipReason.isEmpty()) {
                m_keyedSkipReason = reason;
            }
            return reason;
        };
        if (const QString reason = keyedSkipReason(); reason.isEmpty()) {
            stageMeterScale(o);
        } else {
            recordSkipped(QStringLiteral("meter-scale"),
                          QStringLiteral("Meters read the right NUMBER, not just a number"),
                          reason);
        }
        // Only the mic-gain half of control-effect keys; its RF gain probe receives.
        stageControlEffect(o, keyedSkipReason());
        // After the keyed stages: a TX meter has no value until something has transmitted.
        stageMeterInventory();
    }

    cleanup();
    epilogue.dismiss();

    // What this instrument CANNOT determine, stated as work for a human rather
    // than omitted. Everything here needs either a second receiver, an ear, or
    // equipment this application does not have — and pretending otherwise is
    // exactly how a wrong-sideband transmitter passed every check it had.
    QJsonArray manual{
        QJsonObject{
            {QStringLiteral("check"), QStringLiteral("Sideband against an unrelated receiver")},
            {QStringLiteral("why"), QStringLiteral(
                "The sideband stage above demodulates our own transmission, which "
                "is a different path from the panadapter but still our own code. "
                "Two errors in the same direction would agree. Tune a separate "
                "radio to the same frequency and confirm the mode matches.")}},
        QJsonObject{
            {QStringLiteral("check"), QStringLiteral("Audio quality and intelligibility")},
            {QStringLiteral("why"), QStringLiteral(
                "Level and frequency can both be correct while the audio is "
                "clipped, aliased or unintelligible. Nothing here measures "
                "distortion. Listen on another receiver.")}},
        QJsonObject{
            {QStringLiteral("check"), QStringLiteral("Occupied bandwidth and splatter")},
            {QStringLiteral("why"), QStringLiteral(
                "A modulator can hit 85 dB opposite-sideband suppression and "
                "still radiate outside its passband — that happened here, and "
                "only a deliberate out-of-band probe found it. Check the signal "
                "width on a second receiver's panadapter.")}},
        QJsonObject{
            {QStringLiteral("check"), QStringLiteral("Harmonics and spurs")},
            {QStringLiteral("why"), QStringLiteral(
                "The receive window is a few tens of kHz wide and centred on the "
                "transmit frequency, so it cannot see a harmonic by construction.")}},
        QJsonObject{
            {QStringLiteral("check"), QStringLiteral("ALC behaviour on real speech")},
            {QStringLiteral("why"), QStringLiteral(
                "A steady tone cannot reveal pumping between words or a first "
                "syllable lost to the attack. Speak, and listen.")}},
        QJsonObject{
            {QStringLiteral("check"), QStringLiteral("Long-transmission thermal behaviour")},
            {QStringLiteral("why"), QStringLiteral(
                "These stages key for a few seconds each. A net-length "
                "transmission is a different question for the PA.")}},
    };

    if (doRx) {
        manual.append(QJsonObject{
            {QStringLiteral("check"), QStringLiteral(
                "Panadapter versus demodulator, with a signal OFF centre")},
            {QStringLiteral("why"), QStringLiteral(
                "They are independent consumers of the same buffer and can "
                "disagree; when they did, each had the other's convention. A "
                "mirror is invisible on the pan centre, so the signal must be "
                "off-axis. This is the check that found the receive inversion, "
                "and it is not yet automated.")}});
        manual.append(QJsonObject{
            {QStringLiteral("check"), QStringLiteral(
                "Spots from a third party in the mode under test")},
            {QStringLiteral("why"), QStringLiteral(
                "PSK Reporter or a cluster spot is evidence that cannot come "
                "from a self-consistent loop. The receive bring-up ended with 63 "
                "spots on 14.074 DIGU — the first proof that was not our own "
                "code agreeing with itself.")}});
    }

    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("kind"), QStringLiteral("radio-bringup-diagnostic")},
        {QStringLiteral("phase"),
             o.phase == Phase::Tune   ? QStringLiteral("tune")
           : o.phase == Phase::Rx     ? QStringLiteral("rx")
           : o.phase == Phase::Tx     ? QStringLiteral("tx")
           : o.phase == Phase::Meters ? QStringLiteral("meters")
                                      : QStringLiteral("all")},
        {QStringLiteral("note"), QStringLiteral(
            "Diagnostic only — this deliberately does not pass or fail. Read the "
            "concerns, then the measurements.")},
        {QStringLiteral("radio"), QJsonObject{
            {QStringLiteral("family"), m_radio ? m_radio->family() : QString()},
            // The dial the KEYED stages ran on. Reported because an earlier
            // version left the receive stages' reference carrier in place and
            // this field went on claiming the requested frequency regardless.
            {QStringLiteral("frequencyMhz"), o.frequencyMhz},
            {QStringLiteral("mode"), o.mode},
            // The clamp and report share one ceiling. The clamped-from value
            // is null when the operator's setting was already within it.
            {QStringLiteral("txPowerCeilingPercent"), o.maxRfPowerPercent},
            {QStringLiteral("rfPowerClampedFromPercent"),
             powerToRestore >= 0 ? QJsonValue(powerToRestore) : QJsonValue()},
            // Original direction when simplex was requested, independent of readback.
            {QStringLiteral("duplexClearedForRun"),
             duplexToRestore ? QJsonValue(duplexToRestore->direction) : QJsonValue()},
            {QStringLiteral("rfStimulusDbfs"), o.rfStimulusDbfs}}},
        // KEYS THE RADIO REFUSED. runPttPreflight can block a key (band limits,
        // interlocks) and requestPttOn returns void, so a refusal is otherwise
        // silent and every stage below reports its own subject as broken. A
        // non-zero count here invalidates the transmit stages rather than
        // merely annotating them.
        {QStringLiteral("keyRefusals"), m_keyRefusals},
        {QStringLiteral("diagnosticKeyRefusal"), state.refusedBecause},
        // DID ANY OF IT ACTUALLY RADIATE. Reported at the top level, not only
        // inside the meters phase, because a run that keyed cleanly and put out
        // no RF invalidates every transmit measurement in it in exactly the way
        // keyRefusals above invalidates a run the radio declined to key — and
        // that case is harder to notice, since nothing refused anything.
        {QStringLiteral("keyedRf"), QJsonObject{
            {QStringLiteral("confirmed"), keyedRfConfirmed()},
            {QStringLiteral("keyedWindows"), m_keyedWindows},
            {QStringLiteral("maxWattsWhileKeyed"),
             m_keyedRfSamples > 0 ? QJsonValue(m_keyedFwdWattsMax) : QJsonValue()},
            {QStringLiteral("floorWatts"), static_cast<double>(kKeyedRfFloorWatts)},
            // Asked of the model, not of the observation flag — see the same
            // field in stageMeterInventory for why the two differ on a run
            // where no keyed window ever looked.
            {QStringLiteral("forwardPowerMeterDefined"),
             m_radio && m_radio->meterModel().findMeter(
                 QStringLiteral("TX"), QStringLiteral("FWDPWR")) >= 0}}},
        {QStringLiteral("stages"), m_stages},
        {QStringLiteral("manualChecks"), manual},
    };
}

}  // namespace AetherSDR
