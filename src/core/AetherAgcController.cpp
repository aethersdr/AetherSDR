#include "core/AetherAgcController.h"

#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/LogManager.h"
#include "core/RadioSettingsScope.h"
#include "core/backends/RadioCapabilities.h"
#include "models/BandSettings.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QJsonDocument>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

const QString kFeature = QStringLiteral("AetherAgc");
constexpr int kSchema = 1;
const QString kMarks = QStringLiteral("radioAgcBefore");  // band -> speed, slice, antenna
const QString kThresholds = QStringLiteral("thresholds"); // place -> dBFS
const QString kOff = QStringLiteral("off");

bool isSpeed(const QString& speed)
{
    return speed == QLatin1String("slow") || speed == QLatin1String("med")
        || speed == QLatin1String("fast");
}

WcpAgc::Speed speedOf(const QString& speed)
{
    return speed == QLatin1String("slow") ? WcpAgc::kSlow
        : speed == QLatin1String("fast") ? WcpAgc::kFast : WcpAgc::kMedium;
}

struct Method {
    NrMethod method;
    const char* name;
};
constexpr Method kMethods[] = {
    {NrMethod::Nr2, "NR2"},   {NrMethod::Nr4, "NR4"}, {NrMethod::Mnr, "MNR"},
    {NrMethod::Dfnr, "DFNR"}, {NrMethod::Rn2, "RN2"}, {NrMethod::Bnr, "BNR"},
    {NrMethod::Nnr, "NNR"},
};

// The slice volume over the one AetherAGC was set up at. The audio arrives
// scaled by it, by the radio's own curve.
constexpr double kReferenceVolume = 50.0;
double volumeDb(const RadioModel& radio, float volume)
{
    const auto clientAgc = radio.backendCapabilities().clientAgc;
    return 20.0 * (clientAgc ? clientAgc->sliceVolumeExponent : 1.0)
        * std::log10(std::clamp(static_cast<double>(volume), 1.0, 100.0) / kReferenceVolume);
}

bool audible(const SliceModel& slice)
{
    // In the radio's own stream: a receiver played in a slice's place isn't.
    return !slice.flexAudioMute() && slice.flexAudioGain() > 0.0f;
}

}  // namespace

AetherAgcController::AetherAgcController(AudioEngine* audio, RadioModel* radio, QObject* parent)
    : QObject(parent)
    , m_audio(audio)
    , m_radio(radio)
{
    const QJsonObject o = QJsonDocument::fromJson(
        AppSettings::instance().value(kFeature).toString().toUtf8()).object();
    if (const QString speed = o["speed"].toString(); isSpeed(speed)) {
        m_speed = speed;
    }
    m_auto = o["auto"].toBool(false);
    m_thresholdDb = std::clamp(o["thresholdDb"].toDouble(m_thresholdDb), AetherAgcStage::kLowestDb, AetherAgcStage::kHighestDb);

    m_places = o["places"].toObject();
    for (const Method& m : kMethods) {
        const QString place = m_places.value(QLatin1String(m.name)).toString();
        if (m_audio && (place == QLatin1String("before") || place == QLatin1String("after"))) {
            m_audio->setAetherAgcPlace(m.method, place == QLatin1String("before")
                ? AetherAgcStage::Place::BeforeNr : AetherAgcStage::Place::AfterNr);
        }
    }

    connect(&m_handoff, &AetherAgcHandoff::engineWanted, this, [this](bool on) {
        if (m_audio) {
            m_audio->setAetherAgcEnabled(on);
        }
    });
    connect(&m_handoff, &AetherAgcHandoff::lostSlice, this, [this] {
        m_resumeTicks = kResumeMs / kTickMs;
    });
    connect(&m_handoff, &AetherAgcHandoff::radioTookOver, this, [this] {
        // Or this is an old report, and "off" still on its way to the radio. So
        // the note stays until that has shown.
        m_settleTicks = kSettleMs / kTickMs;
    });
    connect(&m_handoff, &AetherAgcHandoff::gaveBack, this, [this] {
        // Where the slice is now. A band it just left still has its AGC off.
        if (m_taken) {
            clearMark(BandSettings::bandForFrequency(m_taken->frequency()));
        }
    });
    if (radio) {
        // While the radio can still be told.
        connect(radio, &RadioModel::aboutToDisconnect, this, [this] {
            m_resumeTicks = 0;
            if (m_handoff.isActive()) {
                rememberThreshold();
                m_handoff.giveBackNow();
                emit changed();
            }
        });
    }
    connect(&m_handoff, &AetherAgcHandoff::letGo, this, [this](const QString& why) {
        rememberThreshold();
        m_note = why;
        emit changed();
    });
    // The mutes and gains of every slice, the audio's format, PC Audio, the
    // band: looked at, like AetherRX's page does, instead of a dozen signals.
    m_tick.setInterval(kTickMs);
    connect(&m_tick, &QTimer::timeout, this, &AetherAgcController::look);
    m_tick.start();
}

AetherAgcController::~AetherAgcController()
{
    disconnect(&m_handoff, nullptr, this, nullptr);
}

void AetherAgcController::setSliceSource(std::function<SliceModel*()> source)
{
    m_source = std::move(source);
}

// ── What it depends on ──────────────────────────────────────────────────

AetherAgcHandoff::Conditions AetherAgcController::conditionsFor(const SliceModel* slice) const
{
    AetherAgcHandoff::Conditions c;
    if (!m_radio || !slice) {
        return c;
    }
    const RadioCapabilities caps = m_radio->backendCapabilities();
    c.connected = m_radio->isConnected();
    c.fullDuplex = m_radio->fullDuplexEnabled();
    c.pcAudio = AppSettings::instance().value(QStringLiteral("PcAudioEnabled"),
                                              QStringLiteral("True")).toString()
        == QLatin1String("True");
    c.float32Audio = m_radio->speakerAudioIsFloat32();
    c.radioAgcCanBeOff = caps.clientAgc && caps.agcModes.contains(kOff)
        && (!caps.receiveDspControl || caps.receiveDspControl->supports(
                ReceiveDspControl::Feature::Agc, slice->mode()));
    c.otherReceiver = slice->externalReceiveReplacementActive()
        || slice->decodedAudioReplacementActive();
    c.sliceIsAudible = audible(*slice);
    const auto slices = m_radio->slices();
    c.audibleSlices = static_cast<int>(std::ranges::count_if(slices, [](const SliceModel* other) {
        return other && audible(*other);
    }));
    return c;
}

QString AetherAgcController::reasonAgainst() const
{
    const SliceModel* slice = m_handoff.slice() ? m_handoff.slice() : active();
    if (!slice && m_radio && m_radio->isConnected()) {
        return tr("No slice.");
    }
    return AetherAgcHandoff::reasonAgainst(conditionsFor(slice));
}

QString AetherAgcController::placeKey(const SliceModel& slice) const
{
    return BandSettings::bandForFrequency(slice.frequency()) + QLatin1Char('|')
        + slice.rxAntenna();
}

void AetherAgcController::look()
{
    if (!m_radio || !m_radio->isConnected()) {
        if (m_handoff.isActive()) {
            m_handoff.setConditions({});  // lets go, sends nothing
        }
        m_radioKey.clear();
        m_resumeTicks = 0;
        m_settleTicks = 0;
        m_seen.clear();
        return;
    }
    loadRadio();
    if (m_handoff.isActive()) {
        if (!m_radio->slices().contains(m_handoff.slice())) {
            m_handoff.sliceClosed();
        } else {
            m_handoff.setConditions(conditionsFor(m_handoff.slice()));
        }
    }
    if (m_handoff.isActive()) {
        followPlace();
        followVolume();
    } else if (m_resumeTicks > 0 && (--m_resumeTicks, resume())) {
        // on again
    } else if (m_settleTicks > 0) {
        --m_settleTicks;
    } else {
        putBackMarked();
    }
    noteSlices();
}

void AetherAgcController::noteSlices()
{
    m_seen.clear();
    for (SliceModel* slice : m_radio->slices()) {
        if (slice && !slice->externalReceiveReplacementActive()) {
            m_seen.insert(slice, {slice, BandSettings::bandForFrequency(slice->frequency()),
                                  slice->agcModeToKeep() == kOff});
        }
    }
}

void AetherAgcController::followVolume()
{
    // Otherwise the AGC would turn up what the operator turned down.
    if (m_audio && m_handoff.slice()) {
        m_audio->setAetherAgcVolumeDb(volumeDb(*m_radio, m_handoff.slice()->flexAudioGain()));
    }
}

// ── On and off ──────────────────────────────────────────────────────────

void AetherAgcController::setOn(bool on)
{
    if (on && m_handoff.isActive()) {
        return;  // another slice may be the active one now
    }
    m_resumeTicks = 0;
    m_note.clear();
    if (on) {
        loadRadio();
        takeOver();
    } else if (m_handoff.isActive()) {
        rememberThreshold();
        m_handoff.giveBack();
    }
    emit changed();
}

bool AetherAgcController::resume()
{
    // The radio gives the slice it makes anew the same number. Another one the
    // operator has to choose.
    const SliceModel* slice = active();
    return slice && slice->sliceId() == m_sliceId && takeOver();
}

bool AetherAgcController::takeOver()
{
    SliceModel* slice = active();
    if (!slice) {
        return false;
    }
    m_handoff.setConditions(conditionsFor(slice));
    if (!m_handoff.reasonAgainst().isEmpty()) {
        return false;
    }
    const QString band = BandSettings::bandForFrequency(slice->frequency());
    const QString mode = slice->agcMode();
    // Off because of us, on an earlier visit: the speed before that counts.
    const QString marked = markedSpeed(*slice);
    const QString before = mode == kOff && !marked.isEmpty() ? marked : mode;
    m_place = placeKey(*slice);
    m_markedBand = band;
    m_sliceId = slice->sliceId();
    m_taken = slice;
    m_settleTicks = 0;
    if (isSpeed(before)) {
        mark(*slice, before);  // first: a crash may follow
    }
    if (m_audio) {
        m_audio->setAetherAgcVolumeDb(volumeDb(*m_radio, slice->flexAudioGain()));
        m_audio->setAetherAgcSpeed(speedOf(m_speed));
        m_audio->setAetherAgcThresholdDb(m_thresholdDb);
    }
    startAuto();
    if (!m_handoff.takeOver(slice, before)) {
        return false;
    }
    // At once, not at the next look: the volume is turned by hand.
    disconnect(m_volume);
    m_volume = connect(slice, &SliceModel::audioGainChanged, this, [this, slice] {
        if (m_handoff.slice() == slice) {
            followVolume();
        }
    });
    m_resumeTicks = 0;
    m_note.clear();
    emit changed();
    return true;
}

void AetherAgcController::shutDown()
{
    m_tick.stop();
    m_resumeTicks = 0;
    if (m_handoff.isActive()) {
        if (m_radio && m_radio->isConnected()) {
            rememberThreshold();
            m_handoff.giveBackNow();
        } else {
            m_handoff.setConditions({});  // sends nothing, and the note stays
        }
    }
}

void AetherAgcController::followPlace()
{
    const SliceModel& slice = *m_handoff.slice();
    const QString place = placeKey(slice);
    if (place == m_place) {
        // A bookmark may have brought another speed to go back to.
        const QString before = m_handoff.speedBefore();
        if (isSpeed(before)) {
            mark(slice, before);
        } else {
            clearMark(m_markedBand);
        }
        return;
    }
    rememberThreshold();
    m_place = place;
    // The band it left may come back with its AGC off, so that note stays.
    m_markedBand = BandSettings::bandForFrequency(slice.frequency());
    if (isSpeed(m_handoff.speedBefore())) {
        mark(slice, m_handoff.speedBefore());
    }
    startAuto();
    emit changed();
}

void AetherAgcController::putBackMarked()
{
    if (m_doc[kMarks].toObject().isEmpty()) {
        return;
    }
    for (SliceModel* slice : m_radio->slices()) {
        if (!slice || slice->externalReceiveReplacementActive()) {
            continue;
        }
        const QString band = BandSettings::bandForFrequency(slice->frequency());
        const QString mode = markedSpeed(*slice);
        if (mode.isEmpty()) {
            continue;
        }
        clearMark(band);  // once, whatever it finds
        // Already off on the band it comes from: that was the operator.
        const Seen was = m_seen.value(slice);
        const bool broughtAlong = was.slice == slice && was.band != band && was.off;
        if (slice->agcMode() == kOff && !broughtAlong) {
            qCInfo(lcAudio) << "AetherAGC: back to the radio's AGC" << mode << "on" << band;
            slice->setAgcMode(mode);
        }
    }
}

// ── Around the noise reduction ──────────────────────────────────────────

QString AetherAgcController::noiseReduction() const
{
    const NrMethod method = m_audio ? m_audio->nrMethodInUse() : NrMethod::None;
    const auto* found = std::ranges::find(kMethods, method, &Method::method);
    return found != std::end(kMethods) ? QString::fromLatin1(found->name) : QString();
}

bool AetherAgcController::isBeforeNoiseReduction() const
{
    const NrMethod method = m_audio ? m_audio->nrMethodInUse() : NrMethod::None;
    return method != NrMethod::None
        && m_audio->aetherAgcPlace(method) == AetherAgcStage::Place::BeforeNr;
}

void AetherAgcController::setBeforeNoiseReduction(bool before)
{
    const QString name = noiseReduction();
    if (name.isEmpty() || before == isBeforeNoiseReduction()) {
        return;
    }
    const NrMethod method = m_audio->nrMethodInUse();
    const auto place = before ? AetherAgcStage::Place::BeforeNr : AetherAgcStage::Place::AfterNr;
    if (place == AetherAgcStage::defaultPlace(method)) {
        m_audio->setAetherAgcPlace(method, std::nullopt);
        m_places.remove(name);
    } else {
        m_audio->setAetherAgcPlace(method, place);
        m_places[name] = before ? QStringLiteral("before") : QStringLiteral("after");
    }
    saveSettings();
    emit changed();
}

// ── Settings ────────────────────────────────────────────────────────────

void AetherAgcController::setSpeed(const QString& speed)
{
    if (!isSpeed(speed) || speed == m_speed) {
        return;
    }
    m_speed = speed;
    if (m_audio) {
        m_audio->setAetherAgcSpeed(speedOf(speed));
    }
    saveSettings();
    emit changed();
}

void AetherAgcController::setAuto(bool on)
{
    if (on == m_auto) {
        return;
    }
    if (on) {
        m_auto = true;
        startAuto();
    } else {
        m_thresholdDb = thresholdDb();
        rememberThreshold();
        m_auto = false;
        if (m_audio) {
            m_audio->setAetherAgcThresholdDb(m_thresholdDb);
        }
    }
    saveSettings();
    emit changed();
}

double AetherAgcController::thresholdDb() const
{
    return m_auto && m_audio && isOn() ? m_audio->aetherAgcThresholdDb() : m_thresholdDb;
}

void AetherAgcController::setThresholdDb(double dbfs)
{
    if (!std::isfinite(dbfs)) {
        return;
    }
    rememberThreshold();
    m_auto = false;
    m_thresholdDb = std::clamp(dbfs, AetherAgcStage::kLowestDb, AetherAgcStage::kHighestDb);
    if (m_audio) {
        m_audio->setAetherAgcThresholdDb(m_thresholdDb);
    }
    saveSettings();
    emit changed();
}

void AetherAgcController::startAuto()
{
    if (!m_auto || !m_audio) {
        return;
    }
    const QJsonValue last = m_doc[kThresholds].toObject()[m_place];
    m_audio->setAetherAgcAuto(true, last.isDouble()
        ? std::optional<double>(std::clamp(last.toDouble(), AetherAgcStage::kLowestDb, AetherAgcStage::kHighestDb)) : std::nullopt);
}

void AetherAgcController::rememberThreshold()
{
    if (!m_auto || !m_audio || m_place.isEmpty()) {
        return;
    }
    if (const auto found = m_audio->aetherAgcAutoThresholdDb()) {
        QJsonObject thresholds = m_doc[kThresholds].toObject();
        thresholds[m_place] = std::round(*found * 10.0) / 10.0;
        m_doc[kThresholds] = thresholds;
        saveRadio();
    }
}

void AetherAgcController::mark(const SliceModel& slice, const QString& speed)
{
    const QString band = BandSettings::bandForFrequency(slice.frequency());
    const QJsonObject note{{"speed", speed}, {"slice", slice.sliceId()}, {"antenna", slice.rxAntenna()}};
    QJsonObject marks = m_doc[kMarks].toObject();
    if (marks[band].toObject() == note) {
        return;
    }
    marks[band] = note;
    m_doc[kMarks] = marks;
    saveRadio();
}

void AetherAgcController::clearMark(const QString& band)
{
    QJsonObject marks = m_doc[kMarks].toObject();
    if (!marks.contains(band)) {
        return;
    }
    marks.remove(band);
    m_doc[kMarks] = marks;
    saveRadio();
}

QString AetherAgcController::markedSpeed(const SliceModel& slice) const
{
    const QJsonObject note = m_doc[kMarks].toObject()
        [BandSettings::bandForFrequency(slice.frequency())].toObject();
    const QString speed = note["speed"].toString();
    return isSpeed(speed) && note["slice"].toInt(-1) == slice.sliceId()
        && note["antenna"].toString() == slice.rxAntenna() ? speed : QString();
}

void AetherAgcController::loadRadio()
{
    const RadioSettingsScope scope = m_radio->settingsScope();
    const QString key = scope.family() + QLatin1Char('|') + scope.radioId();
    if (key == m_radioKey) {
        return;
    }
    m_radioKey = key;
    m_doc = scope.hasRadioIdentity() ? scope.featureExact(kFeature) : QJsonObject{};
}

void AetherAgcController::saveRadio()
{
    if (!m_radio) {
        return;
    }
    const RadioSettingsScope scope = m_radio->settingsScope();
    if (!scope.hasRadioIdentity()
        || m_radioKey != scope.family() + QLatin1Char('|') + scope.radioId()) {
        return;  // another radio's, or nobody's: it lasts for the session
    }
    int schema = 0;
    scope.featureExact(kFeature, &schema);
    if (schema > kSchema || !scope.setFeature(kFeature, kSchema, m_doc)) {
        qCWarning(lcAudio) << "AetherAGC: could not store what belongs to this radio";
        return;
    }
    AppSettings::instance().save();
}

void AetherAgcController::saveSettings() const
{
    auto& settings = AppSettings::instance();
    settings.setValue(kFeature, QString::fromUtf8(QJsonDocument(QJsonObject{
        {"speed", m_speed}, {"auto", m_auto}, {"thresholdDb", m_thresholdDb},
        {"places", m_places},
    }).toJson(QJsonDocument::Compact)));
    settings.save();
}

}  // namespace AetherSDR
