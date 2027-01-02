#include "models/DiversityModel.h"

#include "core/DiversityIqPair.h"
#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/backends/IRadioBackend.h"
#include "models/BandSettings.h"
#include "models/DaxIqChannelLease.h"
#include "models/MeterModel.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"  // DaxIqModel comes with it
#include "models/SliceModel.h"

#include <QJsonObject>
#include <QScopeGuard>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {
constexpr double kUsable = 0.42;        // of the IQ rate, either side of the center
constexpr double kNeighborHz = 3400.0;  // beyond the passband, with the filter's skirt
constexpr qint64 kEchoMs = 3000;
constexpr double kSame = 0.002;         // what rounding on the way may change
constexpr qint64 kSilentMs = 5000;
constexpr qint64 kSharedMs = 2000;  // see followSharing()
constexpr qint64 kEscEchoMs = 1000;     // a report from before our ESC on or off
constexpr qint64 kBehindMs = 5000;      // then the computer is too slow for it
constexpr double kSecondWidthMhz = 0.2;
constexpr int kTickMs = 100;
constexpr int kLevelNoteMs = 15000;
// A new pair, or one without ESC again, still gets its volume and L/R from us.
constexpr int kLevelSettleMs = 1000;
constexpr qint64 kPairMs = 500;         // two S-meter readings of one moment, at most this far apart
constexpr qint64 kLevelEveryMs = 50;
constexpr double kSameSpotMhz = 0.01;   // further away it is another station
constexpr qint64 kMovingMs = 300;       // until both panadapters are where they were sent
constexpr qint64 kMovingWanMs = 1000;
constexpr int kLeftoversMs = 4000;      // after connecting, until the radio has restored its panadapters
const QString kFeature = QStringLiteral("AutoEsc");
constexpr int kSchema = 1;
constexpr qint64 kLearnMs = 10000;      // of steering: then it was no passing thing
constexpr qint64 kBeamStillMs = 5000;   // then it has arrived, also where headings come seldom
constexpr double kBeamStill = 1.0;      // degrees

// Out of a band and back in, as at its edge, isn't another band.
bool onOtherBand(double fromMhz, double toMhz)
{
    const QString from = BandSettings::bandForFrequency(fromMhz);
    const QString to = BandSettings::bandForFrequency(toMhz);
    const QString outside = QStringLiteral("GEN");
    return from != to && ((from != outside && to != outside) || std::abs(toMhz - fromMhz) > 1.0);
}

qint64 steadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

// The part that needs the CPU, on its own thread. Calls and answers carry the
// run they belong to, so nothing of an earlier one is taken for this one's.
class EscWorker : public QObject {
    Q_OBJECT
public:
    void start(int run)
    {
        m_run = run;
        m_behindMs = 0;
        m_pair.reset();
        m_pilot.reset();
        m_said.reset();
        m_samples = 0;
        m_flowed = false;
        m_aligned = false;
    }
    void begin(int run, const EscAutopilot::Spot& spot, const EscAutopilot::Setting& current, bool held)
    {
        if (run != m_run) { return; }
        if (!m_pilot) { m_pilot.emplace(); }
        m_pilot->setSecondAllowed(true);
        m_pilot->begin(spot, current);
        m_pilot->setHeld(held);
        m_spot = spot;
        report();
    }
    void hold(int run, bool held)
    {
        if (run == m_run && m_pilot) { m_pilot->setHeld(held); }
    }
    void compare(int run, bool on)
    {
        if (run != m_run || !m_pilot) { return; }
        m_pilot->setComparing(on);
        report();
    }
    void level(int run, double db)
    {
        if (run == m_run && m_pilot) { m_pilot->level(db); }
    }
    // How long ago what it works on was sent here. From any thread.
    [[nodiscard]] qint64 behindMs() const { return m_behindMs; }
    void feed(int run, qint64 sentMs, int antenna, qint64 timeNs, int rate, const QVector<float>& iq)
    {
        if (run == m_run) { m_behindMs = steadyMs() - sentMs; }
        if (run != m_run || !m_pilot || rate != static_cast<int>(m_spot.sampleRate)) { return; }
        m_pair.feed(antenna, timeNs, rate, iq.constData(), static_cast<std::size_t>(iq.size() / 2));
        const DiversityIqPair::Block block = m_pair.take();
        const bool wereAligned = std::exchange(m_aligned, m_pair.aligned());
        if (wereAligned && !m_aligned) { m_pilot->interrupted(); }
        if (block.restarted && m_flowed && wereAligned) {
            // One stream went quiet and the rest was thrown away: start over.
            // A short loss ends in being lined up again, with the phase as it
            // was: interrupted() above is enough.
            m_flowed = false;
            emit restarted(m_run);
        }
        if (block.a.empty()) { return; }
        m_flowed = true;
        m_pilot->setComparable(m_pair.aligned());
        m_pilot->process(block.a.data(), block.b.data(), block.a.size());
        if (const auto next = m_pilot->takeSetting()) {
            emit setting(m_run, next->phaseRad, next->gain, next->second,
                         m_pilot->state() == EscAutopilot::State::Measuring || m_pilot->isComparing());
        }
        m_samples += static_cast<qint64>(block.a.size());
        m_untilPicture += static_cast<qint64>(block.a.size());
        if (m_untilPicture >= rate * qint64{DiversityModel::kSampleMs} / 1000) {
            m_untilPicture = 0;
            if (const auto now = m_pilot->picture()) { emit picture(m_run, *now); }
        }
        if (m_samples >= rate / 4 || m_said != m_pilot->state()) { report(); }
    }

signals:
    void setting(int run, double phaseRad, double gain, bool second, bool test);
    void state(int run, int state, double gainDb, bool comparing);  // NaN: none
    void restarted(int run);
    void picture(int run, const AetherSDR::EscAutopilot::Picture& picture);

private:
    void report()
    {
        m_samples = 0;
        m_said = m_pilot->state();
        emit state(m_run, static_cast<int>(*m_said), m_pilot->gainDb().value_or(std::nan("")),
                   m_pilot->isComparing());
    }

    int m_run{0};
    std::atomic<qint64> m_behindMs{0};
    DiversityIqPair m_pair;
    std::optional<EscAutopilot> m_pilot;
    EscAutopilot::Spot m_spot;
    std::optional<EscAutopilot::State> m_said;
    qint64 m_samples{0};
    qint64 m_untilPicture{0};
    bool m_flowed{false};
    bool m_aligned{false};
};

DiversityModel::DiversityModel(RadioModel& radio, QObject* parent)
    : QObject(parent)
    , m_radio(radio)
    , m_worker(new EscWorker)
{
    m_worker->moveToThread(&m_thread);
    m_thread.setObjectName(QStringLiteral("AutoEsc"));
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &EscWorker::setting, this, [this](int run, double phase, double gain, bool second, bool test) {
        if (run == m_run && m_on) { apply({phase, gain, second}, test); }
    });
    connect(m_worker, &EscWorker::state, this, [this](int run, int state, double gainDb, bool comparing) {
        if (run != m_run || !m_on) { return; }
        const auto now = static_cast<EscAutopilot::State>(state);
        const std::optional<double> gain = std::isnan(gainDb) ? std::nullopt : std::optional<double>(gainDb);
        if (m_state == now && m_gainDb == gain && m_comparing == comparing) { return; }
        m_comparing = comparing;
        if (now == EscAutopilot::State::Steering && m_state != now) { m_steeringSinceMs = m_clock.elapsed(); }
        m_state = now;
        m_gainDb = gain;
        emit changed();
    });
    connect(m_worker, &EscWorker::picture, this, [this](int run, const EscAutopilot::Picture& picture) {
        if (run == m_run && m_on && !m_held) { m_fresh = picture; }
    });
    connect(m_worker, &EscWorker::restarted, this, [this](int run) {
        if (run == m_run && m_on) { beginSpot(); }
    });
    m_tick.setInterval(kTickMs);
    connect(&m_tick, &QTimer::timeout, this, &DiversityModel::tick);
    m_leftovers.setSingleShot(true);
    m_leftovers.setInterval(kLeftoversMs);
    connect(&m_leftovers, &QTimer::timeout, this, &DiversityModel::giveBackLeftovers);
    m_payBack.setInterval(kTickMs);
    connect(&m_payBack, &QTimer::timeout, this, &DiversityModel::giveBackOwed);
    connect(&m_radio, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (connected) { m_leftovers.start(); return; }
        m_leftovers.stop();
        m_payBack.stop();
        m_owed.reset();  // the note stays for the next connection
    });
    // While the radio can still be told.
    connect(&m_radio, &RadioModel::aboutToDisconnect, this, [this] { setOn(false); });
    connect(&m_radio.meterModel(), &MeterModel::sLevelChanged, this, &DiversityModel::noteLevel);
    connect(&m_radio, &RadioModel::sliceAdded, this, &DiversityModel::watchEsc);
    connect(&m_radio, &RadioModel::sliceAdded, this, &DiversityModel::watchSound);
    for (SliceModel* slice : m_radio.slices()) { watchEsc(slice); watchSound(slice); }
    m_levelTick.setInterval(kTickMs);
    connect(&m_levelTick, &QTimer::timeout, this, &DiversityModel::followAutoLevel);
    m_levelNoteTimer.setSingleShot(true);
    m_levelNoteTimer.setInterval(kLevelNoteMs);
    connect(&m_levelNoteTimer, &QTimer::timeout, this, [this] {
        m_levelNote.clear();
        emit changed();
    });
    // It would keep the second antenna's panadapter.
    connect(&m_radio, &RadioModel::globalProfileAboutToBeStored, this, [this] { letGo(tr("A profile was saved.")); });
    connect(&m_radio, &RadioModel::panBandAboutToDispatch, this, [this](const QString& panId) {
        // The radio keeps the mute with the band it leaves. And it remembers the
        // band as the last panadapter there was: that has to be the operator's,
        // not the one with the second antenna's IQ.
        if (m_pan && m_pan->panId() == panId) { letGo(tr("The band was changed.")); }
    });
    // Before the operator's, so that theirs is the last one to leave a band.
    connect(&m_radio, &RadioModel::panCenterAboutToDispatch, this, [this](const QString& panId, double centerMhz) {
        if (!m_pan || m_pan->panId() != panId || centerMhz == m_centerMhz || !followCenter(centerMhz)) { return; }
        QMetaObject::invokeMethod(this, &DiversityModel::spotChanged, Qt::QueuedConnection);  // once it is there
    });
    m_clock.start();
    m_thread.start();
}

DiversityModel::~DiversityModel()
{
    stop();
    m_thread.quit();
    m_thread.wait();
}

SliceModel* DiversityModel::slice() const
{
    if (m_on) { return m_slice; }
    SliceModel* chosen = m_source ? m_source() : nullptr;
    if (!chosen || !chosen->isDiversityChild()) { return chosen; }
    for (SliceModel* other : m_radio.slices()) {
        if (other && other->isDiversityParent() && other->panId() == chosen->panId()) { return other; }
    }
    return chosen;
}

QString DiversityModel::antenna(bool second) const
{
    const SliceModel* main = slice();
    const SliceModel* heard = main && second ? partner(*main) : main;
    if (main && !second && m_awayFrom) {
        if (const auto own = m_awayFrom(main->panId())) { return *own; }
    }
    return heard ? heard->rxAntenna() : QString();
}

SliceModel* DiversityModel::linkedSlice() const
{
    const SliceModel* main = slice();
    return main && main->isDiversityParent() ? partner(*main) : nullptr;
}

void DiversityModel::setEscOn(bool on)
{
    if (!on && m_on) {
        m_note.clear();
        stop(true);
    }
    SliceModel* main = slice();
    if (main && main->isDiversityParent() && reasonForRadio().isEmpty()) { main->setEscEnabled(on); }
    emit changed();
}

void DiversityModel::followPair(SliceModel* main, SliceModel* second)
{
    const QString antennas[2]{main ? main->rxAntenna() : QString(), second ? second->rxAntenna() : QString()};
    const double mhz = main ? main->frequency() : 0.0;
    if (main == m_levelMain && second == m_levelSecond && antennas[0] == m_levelAntennas[0]
        && antennas[1] == m_levelAntennas[1] && std::abs(mhz - m_levelMhz) < kSameSpotMhz) {
        return;
    }
    m_levelMain = main;
    m_levelSecond = second;
    m_levelAntennas[0] = antennas[0];
    m_levelAntennas[1] = antennas[1];
    m_levelMhz = mhz;
    m_firstLevel.reset();
    m_levels.clear();
    if (m_leveling && m_match.restart) { m_match.restart(); }
    emit leveled();
}

void DiversityModel::watchSound(SliceModel* slice)
{
    // Only what is asked for here, not what the radio reports, as after a change of band.
    connect(slice, &SliceModel::receiveAudioRequested, this, [this, slice](const SliceAudioRequest& request) {
        using Field = SliceAudioRequest::Field;
        if (!m_autoLevel || m_matching || m_writing || m_radio.isMatchingDiversityChild()
            || (m_match.appSetsSound && m_match.appSetsSound())
            || (request.field != Field::Gain && request.field != Field::Pan)) {
            return;
        }
        if (request.field == Field::Pan) {
            keepEars(slice->isDiversityChild() ? slice : slice->isDiversityParent() ? partner(*slice) : nullptr);
        }
        // With ESC on it is the volume of both together.
        const SliceModel* main = heardPair();
        if (!main || (slice != main && slice != partner(*main)) || m_on || main->escEnabled()
            || slice->externalReceiveReplacementActive()) {
            return;
        }
        setAutoLevelOn(false);
        m_levelNote = request.field == Field::Gain ? tr("The volume was changed, so Auto Level let go.")
                                                   : tr("L/R was changed, so Auto Level let go.");
        m_levelNoteTimer.start();
        emit changed();
    });
}

// The pair of the chosen slice. While Auto Level is on and another slice is
// chosen, it stays with the pair that plays.
SliceModel* DiversityModel::heardPair() const
{
    SliceModel* main = slice();
    if (main && main->isDiversityParent() && partner(*main)) { return main; }
    if (!m_autoLevel) { return nullptr; }
    SliceModel* found = nullptr;
    for (SliceModel* other : m_radio.slices()) {
        if (!other || !other->isDiversityParent() || !partner(*other)) { continue; }
        if (!other->audioMute()) { return other; }
        if (!found) { found = other; }
    }
    return found;
}

void DiversityModel::setAutoLevelOn(bool on)
{
    m_levelNote.clear();
    if (on == m_autoLevel || (on && !reasonAgainstAutoLevel().isEmpty())) { return; }
    m_autoLevel = on;
    m_earsKept.clear();
    m_middleSinceMs = -1;
    on ? m_levelTick.start() : m_levelTick.stop();
    followAutoLevel();
    emit changed();
}

void DiversityModel::followAutoLevel()
{
    putFirstInItsEar();
    const bool works = m_autoLevel && reasonAgainstAutoLevel().isEmpty();
    if (works == m_leveling) { return; }
    m_leveling = works;
    if (m_match.run) { m_match.run(works); }
    emit changed();
}

QString DiversityModel::reasonAgainstAutoLevel() const
{
    if (const QString why = reasonAgainstTwoEars(); !why.isEmpty()) { return why; }
    const SliceModel* main = heardPair();
    const int first = main->audioPan();
    const int second = partner(*main)->audioPan();
    if (std::min(first, second) == 0 && std::max(first, second) == 100) { return {}; }
    // Turned on, it puts this right itself.
    if (!m_autoLevel && firstInTheMiddle()) { return {}; }
    return tr("Put one antenna fully left and the other fully right first.");
}

bool DiversityModel::firstInTheMiddle() const
{
    const SliceModel* main = heardPair();
    return main && main->audioPan() == 50 && partner(*main)->audioPan() == 100;
}

// A FLEX keeps a band this way once ESC was turned off on it. Once per pair, and
// not before it has settled: on its way to ESC a new pair looks the same.
void DiversityModel::putFirstInItsEar()
{
    if (!m_autoLevel || !firstInTheMiddle() || m_earsKept.contains(partner(*heardPair())) || !reasonAgainstTwoEars().isEmpty()
        || m_radio.profileLoadRadioStateWritesHeld()) {
        m_middleSinceMs = -1;
        return;
    }
    const qint64 now = m_clock.elapsed();
    if (m_middleSinceMs < 0) { m_middleSinceMs = now; }
    if (now - m_middleSinceMs < kLevelSettleMs) { return; }
    SliceModel* main = heardPair();
    keepEars(partner(*main));
    m_matching = true;
    const auto written = qScopeGuard([this] { m_matching = false; });
    main->setAudioPan(0);
}

// Each pair gets its own second slice, also after a change of band.
void DiversityModel::keepEars(SliceModel* second)
{
    m_earsKept.removeAll(nullptr);
    if (second && !m_earsKept.contains(second)) { m_earsKept.append(second); }
}

QString DiversityModel::reasonAgainstTwoEars() const
{
    if (const QString why = reasonAgainstPairing(); !why.isEmpty()) { return why; }
    const SliceModel* main = heardPair();
    if (!main) { return tr("Turn on DIV first."); }
    const SliceModel* second = partner(*main);
    if (m_on || main->escEnabled()) { return tr("Turn off ESC first."); }
    const auto replaced = [](const SliceModel* one) {
        return one->externalReceiveReplacementActive() || one->decodedAudioReplacementActive();
    };
    if (replaced(main) || replaced(second)) { return tr("Another receiver or decoder plays in place of an antenna."); }
    if (AppSettings::instance().value(QStringLiteral("PcAudioEnabled"), QStringLiteral("True")).toString()
        != QLatin1String("True")) {
        return tr("Turn on PC Audio first.");
    }
    const auto heard = [](const SliceModel* one) { return !one->audioMute() && one->audioGain() > 0.0f; };
    if (!heard(main) || !heard(second)) { return tr("Unmute both antennas first."); }
    const QList<SliceModel*> slices = m_radio.slices();
    if (std::any_of(slices.cbegin(), slices.cend(), [&](const SliceModel* other) {
            return other && other != main && other != second && heard(other);
        })) {
        return tr("Mute the other slices first.");
    }
    return {};
}

std::optional<double> DiversityModel::autoLevelDb(bool second) const
{
    const SliceModel* main = heardPair();
    const SliceModel* one = main && second ? partner(*main) : main;
    if (!m_leveling || !one || !m_match.leftDb) { return std::nullopt; }
    return one->audioPan() < 50 ? m_match.leftDb() : -m_match.leftDb();
}

void DiversityModel::watchEsc(SliceModel* slice)
{
    // Also from the flag in the panadapter.
    disconnect(slice, &SliceModel::controlRequested, this, nullptr);
    connect(slice, &SliceModel::controlRequested, this, [this, slice](const SliceControlRequest& request) {
        if (request.field != SliceControlRequest::Field::EscEnabled || m_settingEsc
            || std::get<bool>(request.value)) {
            return;
        }
        if (m_on && slice == m_slice) { letGo(tr("ESC was turned off.")); }
        soundAfterEsc(slice);
    });
}

void DiversityModel::noteLevel(int sliceId, float dbm)
{
    SliceModel* second = linkedSlice();
    SliceModel* main = second ? slice() : nullptr;
    if (main && isAway(main->panId())) {  // that isn't its antenna
        m_firstLevel.reset();
        return;
    }
    followPair(main, second);
    // With ESC on the main slice is both antennas, or muted for the other.
    if (!main || m_on || main->escEnabled() || m_radio.isRadioTransmitting()) {
        m_firstLevel.reset();
        return;
    }
    const qint64 now = steadyMs();
    if (sliceId == main->sliceId()) {
        m_firstLevel = {now, dbm};
        return;
    }
    if (sliceId != second->sliceId() || !m_firstLevel || now - m_firstLevel->first > kPairMs
        || (!m_levels.empty() && now - m_levels.back().atMs < kLevelEveryMs)) {
        return;
    }
    m_levels.push_back({now, m_firstLevel->second, dbm});
    while (now - m_levels.front().atMs > kLevelsMs + kPairMs) { m_levels.pop_front(); }
    emit leveled();
}

void DiversityModel::soundAfterEsc(SliceModel* mainSlice)
{
    delete m_soundOnce.data();
    SliceModel* linked = mainSlice->isDiversityParent() ? partner(*mainSlice) : nullptr;
    if (!linked) { return; }
    if (!m_on) { m_soundPan = 0; }  // where the radio puts it, should correctOnce() still wait
    auto* once = new QObject(this);
    m_soundOnce = once;
    const auto match = [this, once, main = QPointer(mainSlice), second = QPointer(linked)](bool last) {
        if (m_soundOnce != once || (!last && main && main->escEnabled())) { return; }
        m_soundOnce.clear();
        once->deleteLater();
        if (!main || !second || (m_on && main == m_slice) || main->escEnabled() || !main->isDiversityParent()
            || !second->isDiversityChild() || main->externalReceiveReplacementActive()
            || second->externalReceiveReplacementActive() || !m_radio.isConnected()
            || m_radio.profileLoadRadioStateWritesHeld()) {
            return;
        }
        m_matching = true;
        const auto done = qScopeGuard([this] { m_matching = false; });
        second->setAudioGain(main->audioGain());
        if (main && second) { second->setAudioMute(main->audioMute()); }
        // One antenna in each ear, as when DIV is turned on.
        if (main && second && main->audioPan() == 0 && second->audioPan() == 50) { second->setAudioPan(100); }
        // A band the radio kept with ESC on comes back with both in the middle, and
        // without ESC it then moves the second one only (FLEX-8600).
        else if (main && second && main->audioPan() == 50 && second->audioPan() == 100) { main->setAudioPan(0); }
    };
    // After the radio's word on it, which has its own idea of the sound.
    connect(linked, &SliceModel::audioGainChanged, once, [once, match] {
        QTimer::singleShot(0, once, [match] { match(false); });
    });
    QTimer::singleShot(kEscEchoMs, once, [match] { match(true); });
}

void DiversityModel::sample()
{
    const qint64 now = m_clock.elapsed();
    if (now - m_sampledMs < kSampleMs) { return; }
    m_sampledMs = now;
    learn();
    keepNoteCurrent();
    std::optional<Sample> entry;
    if (m_fresh && m_slice) {
        m_latest = Sample{std::move(*m_fresh), m_slice->escPhaseShift(), m_slice->escGain()};
        entry = Sample{{m_latest->picture.firstDb, m_latest->picture.secondDb, m_latest->picture.heardDb,
                        m_latest->picture.chosenDb, {}},
                       m_latest->phaseRad, m_latest->gain};
    } else if (m_state != EscAutopilot::State::Steering && m_state != EscAutopilot::State::NoSignal) {
        m_latest.reset();  // what it knew is about another frequency
    }
    m_fresh.reset();
    m_history.push_back(std::move(entry));
    if (m_history.size() > kSamples) { m_history.pop_front(); }
    emit sampled();
}

SliceModel* DiversityModel::partner(const SliceModel& slice) const
{
    // The linked slice listens on the same panadapter, whatever the radio's
    // pair number is.
    for (SliceModel* other : m_radio.slices()) {
        if (other && other != &slice && other->isDiversityChild() && other->panId() == slice.panId()) {
            return other;
        }
    }
    return nullptr;
}

QList<int> DiversityModel::freeChannels() const
{
    // From the top: C-QUAM and WFM use channel 1.
    QList<int> free;
    const DaxIqModel& iq = m_radio.daxIqModel();
    for (int channel = m_radio.capabilities().maxDaxIqChannels; channel >= 1; --channel) {
        if (!iq.stream(channel).exists && !iq.createPending(channel)) { free.append(channel); }
    }
    return free;
}

double DiversityModel::offsetHz() const
{
    if (!m_slice || !m_pan) { return 0.0; }
    return (m_slice->frequency() - m_pan->centerMhz()) * 1.0e6 + (m_slice->ritOn() ? m_slice->ritFreq() : 0);
}

double DiversityModel::widestHz() const
{
    if (!m_slice) { return 0.0; }
    const double passband = std::max(std::abs(offsetHz() + m_slice->filterLow()),
                                     std::abs(offsetHz() + m_slice->filterHigh()));
    return std::max(passband + kNeighborHz, std::abs(offsetHz()) + EscAutopilot::kMeterHz);
}

int DiversityModel::rateFor(double widest) const
{
    QList<int> rates = m_radio.daxIqModel().supportedSampleRates();
    std::sort(rates.begin(), rates.end());
    for (const int rate : rates) {
        if (rate >= 48000 && widest <= kUsable * rate) { return rate; }
    }
    return 0;
}

bool DiversityModel::externalReceiverOn(const QString& panId) const
{
    const QList<SliceModel*> slices = m_radio.slices();
    return std::any_of(slices.cbegin(), slices.cend(), [&panId](const SliceModel* slice) {
        return slice && slice->panId() == panId && slice->externalReceiveReplacementActive();
    });
}

QString DiversityModel::reasonForRadio() const
{
    if (!m_radio.isConnected()) { return tr("Connect a radio first."); }
    const auto control = m_radio.backendCapabilities().diversityControl;
    if (!control) { return tr("This radio can't combine two antennas."); }
    if (!control->requiredLicenseFeature.isEmpty()
        && !m_radio.licenseFeatureEnabled(control->requiredLicenseFeature)) {
        return tr("The radio's license doesn't include DIV and ESC.");
    }
    return {};
}

bool DiversityModel::canPair() const
{
    return reasonAgainstPairing().isEmpty();
}

QString DiversityModel::reasonAgainstPairing() const
{
    const QString why = reasonForRadio();
    return why.isEmpty() && !slice() ? tr("Choose a slice first.") : why;
}

bool DiversityModel::isProfileLoading() const
{
    return m_held && !m_lent && !m_radio.isRadioTransmitting();
}

bool DiversityModel::isReceiverLent() const
{
    return m_held && m_lent && !m_radio.isRadioTransmitting();
}

void DiversityModel::setLinearity(LeaseSource lease, std::function<std::optional<QString>(const QString&)> awayFrom)
{
    m_otherLease = std::move(lease);
    m_awayFrom = std::move(awayFrom);
}

std::shared_ptr<DaxIqChannelLease> DiversityModel::lease(const QString& panId) const
{
    return m_on && m_pan && m_pan->panId() == panId && m_leases[0] && m_leases[0]->isHeld() ? m_leases[0] : nullptr;
}

bool DiversityModel::isAway(const QString& panId)
{
    const qint64 now = m_clock.elapsed();
    if (m_awayFrom && m_awayFrom(panId)) {
        m_awayPan = panId;
        // The samples from there are still on their way then.
        m_awayUntilMs = now + (m_radio.isWan() ? kMovingWanMs : kMovingMs);
    }
    return m_awayPan == panId && now < m_awayUntilMs;
}

bool DiversityModel::away()
{
    return m_pan && isAway(m_pan->panId());
}

bool DiversityModel::isShared() const
{
    return m_leases[0].use_count() > 1 && m_leases[0]->isHeld();
}

int DiversityModel::wantedRate() const
{
    const int rate = rateFor(widestHz());
    return rate != 0 && isShared() ? std::max(rate, m_rate) : rate;  // not less than TX Linearity needs
}

// TX Linearity may have asked for more than is needed without it. Not at once:
// it also lets go for a moment when another input is chosen.
void DiversityModel::followSharing()
{
    if (isShared()) { m_sharedMs = m_clock.elapsed(); }
    if (!m_sharedMs || (!isShared() && m_clock.elapsed() - *m_sharedMs < kSharedMs)) { return; }
    if (!isShared()) { m_sharedMs.reset(); }
    const int rate = wantedRate();
    if (rate != 0 && rate != m_rate) { spotChanged(); }
}

void DiversityModel::setRate(int rate)
{
    m_rate = rate;
    DaxIqModel& iq = m_radio.daxIqModel();
    for (const auto& lease : m_leases) {
        if (!lease) { continue; }
        lease->rates.set = rate;
        if (iq.requestedSampleRate(lease->channel()) != rate) { iq.setSampleRate(lease->channel(), rate); }
    }
}

QString DiversityModel::reasonFor(const SliceModel* slice) const
{
    if (const QString why = reasonForRadio(); !why.isEmpty()) { return why; }
    if (!slice) { return tr("Choose a slice first."); }
    // Its note would be replaced by a new one.
    if (m_owed) { return tr("One moment: the radio is loading a profile."); }
    if (m_leftovers.isActive() && !m_radio.settingsScope().featureExact(kFeature).isEmpty()) {
        return tr("One moment: first the radio gets back what was left from last time.");
    }
    if (!slice->isDiversityParent()) { return tr("Turn on DIV first."); }
    const SliceModel* second = partner(*slice);
    if (!second) { return tr("Turn on DIV first."); }
    const PanadapterModel* pan = m_radio.panadapter(slice->panId());
    if (!pan) { return tr("The slice has no panadapter."); }
    if (externalReceiverOn(slice->panId())) { return tr("A KiwiSDR plays on this panadapter."); }
    const QString own = (m_awayFrom ? m_awayFrom(pan->panId()) : std::nullopt).value_or(pan->rxAntenna());
    if (own == second->rxAntenna()) { return tr("Both receivers are on %1.").arg(own); }
    const bool shared = m_otherLease && m_otherLease(pan->panId());
    // The radio sends a panadapter's IQ on one channel only. One that is set but
    // that nobody receives is free.
    if (const int channel = pan->daxiqChannel(); channel != 0 && !shared
        && (!freeChannels().contains(channel) || m_radio.panHasIqStream(pan->panId(), channel))) {
        return tr("This panadapter's IQ is already received on DAX IQ %1.").arg(channel);
    }
    if (freeChannels().size() < (shared ? 1 : 2)) {
        return shared ? tr("A free DAX IQ channel is needed.") : tr("Two free DAX IQ channels are needed.");
    }
    if (m_radio.panadapters().size() >= m_radio.maxPanadapters()
        || m_radio.slices().size() >= m_radio.maxSlices()) {
        return tr("Close a panadapter or slice: the radio needs one free.");
    }
    return {};
}

QString DiversityModel::reasonAgainst() const
{
    return m_on ? QString() : reasonFor(slice());
}

DiversityModel::Activity DiversityModel::activity() const
{
    if (!m_on) { return Activity::Off; }
    if (m_tooFar) { return Activity::TooFar; }
    if (m_held) { return Activity::Held; }
    if (!m_secondHeld || !m_state) { return Activity::Starting; }
    switch (*m_state) {
    case EscAutopilot::State::Settling: return Activity::Settling;
    case EscAutopilot::State::Measuring: return Activity::Measuring;
    case EscAutopilot::State::Steering: return Activity::Steering;
    case EscAutopilot::State::NoSignal: return Activity::NoSignal;
    }
    return Activity::Starting;
}

void DiversityModel::setOn(bool on)
{
    if (on == m_on) { return; }
    m_note.clear();
    if (on) {
        SliceModel* chosen = slice();
        m_note = reasonFor(chosen);
        if (m_note.isEmpty()) { start(chosen); }
    } else {
        stop();
    }
    emit changed();
}

void DiversityModel::start(SliceModel* slice)
{
    ++m_run;
    m_on = true;
    m_slice = slice;
    m_second = partner(*slice);
    m_pan = m_radio.panadapter(slice->panId());
    m_centerMhz = m_pan->centerMhz();
    const std::optional<QString> own = m_awayFrom ? m_awayFrom(m_pan->panId()) : std::nullopt;
    m_mainAntenna = own.value_or(slice->rxAntenna());
    m_panAntenna = own.value_or(m_pan->rxAntenna());
    m_panGain = m_pan->rfGain();
    m_stayedAway = own.has_value();
    m_sharedMs.reset();
    delete m_panLate.data();
    m_secondAntenna = m_second->rxAntenna();
    m_tooFar = false;
    m_testing = false;
    m_stale = false;
    m_held = false;
    m_state.reset();
    m_gainDb.reset();
    m_phase = {slice->escPhaseShift(), {}};
    m_gain = {slice->escGain(), {}};
    m_history.clear();
    m_latest.reset();
    m_fresh.reset();
    m_unusable.clear();
    m_rate = rateFor(widestHz());
    if (m_rate == 0) {
        m_tooFar = true;
        m_rate = 48000;
    }
    DaxIqModel& iq = m_radio.daxIqModel();
    m_leases[0] = m_otherLease ? m_otherLease(m_pan->panId()) : nullptr;
    if (m_leases[0]) {
        m_rate = std::max(m_rate, iq.requestedSampleRate(m_leases[0]->channel()));
    }
    const int run = m_run;
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, run] { worker->start(run); });

    const bool joined = m_leases[0] != nullptr;
    QList<int> free = freeChannels();
    // The one set already, or the second antenna's could get the same.
    if (const auto set = free.indexOf(m_pan->daxiqChannel()); set > 0) { free.move(set, 0); }
    const int panChannel = m_pan->daxiqChannel();
    for (int i = 0; i < 2; ++i) {
        m_channels[i] = m_leases[i] ? m_leases[i]->channel() : free.takeFirst();
        if (!m_leases[i]) {
            m_leases[i] = DaxIqChannelLease::shared(m_radio, m_channels[i]);
            m_leases[i]->rates.before = iq.requestedSampleRate(m_channels[i]);
        }
        m_heardMs[i] = m_clock.elapsed();
    }
    if (!joined) { m_leases[0]->panChannel = panChannel; }
    setRate(m_rate);

    m_wasShown = false;
    m_scope = m_radio.settingsScope();
    m_place.clear();
    m_learned.reset();
    m_recalled = false;
    m_seenNote = {};
    if (!noteBorrowed()) {  // first: a crash may follow
        letGo(tr("The settings can't be written, so a crash could leave the radio changed."));
        return;
    }

    m_links = new QObject(this);
    connect(slice, &SliceModel::escReported, m_links,
            [this](std::optional<double> phaseRad, std::optional<double> gain) {
        const qint64 now = m_clock.elapsed();
        const bool phaseOurs = !phaseRad || m_phase.isOurs(*phaseRad, now);
        const bool gainOurs = !gain || m_gain.isOurs(*gain, now);
        if (!phaseOurs || !gainOurs) { escChangedByHand(); }
    });
    // A value the operator sets is theirs, also if we had it a moment ago.
    connect(slice, &SliceModel::controlRequested, m_links, [this](const SliceControlRequest& request) {
        if (!m_writing && (request.field == SliceControlRequest::Field::EscPhase
                           || request.field == SliceControlRequest::Field::EscGain)) {
            escChangedByHand();
        }
    });
    connect(slice, &SliceModel::frequencyChanged, m_links, [this] { spotChanged(); });
    connect(slice, &SliceModel::filterChanged, m_links, [this] { spotChanged(); });
    connect(slice, &SliceModel::ritChanged, m_links, [this] { spotChanged(); });
    connect(m_pan, &PanadapterModel::infoChanged, m_links, [this] {
        // Zooming changes nothing here.
        if (m_pan && m_pan->centerMhz() != m_centerMhz) { spotChanged(); }
    });
    // An antenna or its gain changes the phase between the two.
    connect(m_pan, &PanadapterModel::rxAntennaChanged, m_links, [this](const QString& antenna) {
        // TX Linearity borrows the receiver, and brings it back as it was.
        if (away() || std::exchange(m_panAntenna, antenna) == antenna) { return; }
        if (m_pan && m_second && m_pan->rxAntenna() == m_second->rxAntenna()) {
            letGo(tr("Both receivers are on %1.").arg(m_pan->rxAntenna()));
        } else {
            beginSpot();
        }
    });
    connect(m_pan, &PanadapterModel::rfGainChanged, m_links, [this] {
        if (away()) { return; }  // the radio keeps one per antenna; tick() looks afterwards
        m_panGain = m_pan->rfGain();
        beginSpot();
    });
    // It may follow its panadapter's later, and what was learned goes by it.
    connect(slice, &SliceModel::rxAntennaChanged, m_links, [this](const QString& antenna) {
        if (!away() && std::exchange(m_mainAntenna, antenna) != antenna) { beginSpot(); }
    });
    const auto again = [this] {
        // Its IQ would still come from the old one, or with the old gain.
        letGo(tr("The second antenna was changed."));
    };
    connect(m_second, &SliceModel::rxAntennaChanged, m_links, [this, again](const QString& antenna) {
        if (antenna != m_secondAntenna) { again(); }
    });
    // Setting up its panadapter, the radio first reports another gain, then the
    // one asked for.
    connect(m_second, &SliceModel::rfGainChanged, m_links, [this, again](float gain) {
        if (m_secondHeld && std::lround(gain) != m_secondGain) { again(); }
    });
    for (SliceModel* each : {m_slice.data(), m_second.data()}) {
        connect(each, &SliceModel::audioMuteChanged, m_links, [this] { keepSound(); });
    }
    connect(m_second, &SliceModel::audioGainChanged, m_links, [this] { keepSound(); });
    connect(m_second, &SliceModel::audioPanChanged, m_links, [this] { keepSound(); });
    // The main slice's volume and balance go on working on what is heard.
    connect(slice, &SliceModel::audioGainChanged, m_links, [this](float gain) {
        if (m_secondAlone && !m_writing && m_second) { m_second->setAudioGain(gain); }
    });
    connect(slice, &SliceModel::audioPanChanged, m_links, [this](int pan) {
        if (!m_secondAlone || m_writing || m_clock.elapsed() < m_soundUntilMs) { return; }
        m_soundPan = pan;
        if (m_second) { m_second->setAudioPan(pan); }
    });
    connect(&m_radio.meterModel(), &MeterModel::escLevelChanged, m_links, [this](int index, float dbm) {
        if (m_slice && index == m_slice->sliceId() && !m_held && !m_secondAlone && !away()) {
            QMetaObject::invokeMethod(m_worker, [worker = m_worker, run = m_run, dbm] { worker->level(run, dbm); });
        }
    });
    connect(&m_radio, &RadioModel::antennaIqLost, m_links, [this] {
        m_secondHeld = false;
        letGo(tr("The radio ended the second antenna's IQ."));
    });

    const RadioControlSession session = m_radio.controlSession();
    const QPointer<PanadapterModel> pan = m_pan;
    const auto bind = [&radio = m_radio, session, pan](const QString& id, int channel) {
        return pan && pan->panId() == id && radio.controlSessionCurrent(session)
            && radio.requestPanIqBinding(pan, channel) != ReceiveDispatch::Unsupported;
    };
    // The second one's panadapter was bound when it was made.
    for (int i = 0; i < 2; ++i) {
        connect(m_leases[i].get(), &DaxIqChannelLease::iqSamples, m_links,
                [this, i](const QVector<float>& iq, int rate, qint64 timeNs) {
            if (timeNs <= 0 || rate != m_rate) {  // tick() lets go if it stays so
                m_unusable = timeNs <= 0 ? tr("The radio's IQ has no time stamps.")
                                         : tr("The sample rate of a DAX IQ channel was changed.");
                return;
            }
            m_heardMs[i] = m_clock.elapsed();
            if (m_held || m_heardMs[i] < m_feedFromMs || away()) { return; }
            QMetaObject::invokeMethod(m_worker, [worker = m_worker, run = m_run, sentMs = steadyMs(), i, timeNs, rate, iq] {
                worker->feed(run, sentMs, i, timeNs, rate, iq);
            });
        });
        connect(m_leases[i].get(), &DaxIqChannelLease::lost, m_links,
                [this] { letGo(tr("The radio ended a DAX IQ stream.")); }, Qt::QueuedConnection);
    }
    m_tick.start();
    if (!joined && !m_leases[0]->acquire(m_pan->panId(), bind)) {
        letGo(tr("DAX IQ %1 could not be started.").arg(m_channels[0]));
        return;
    }
    borrowSecond();
}

void DiversityModel::borrowSecond()
{
    // With the gain it has: the radio keeps one per band and antenna.
    m_askedMhz = m_centerMhz;
    m_secondGain = static_cast<int>(std::lround(m_second->rfGain()));
    const AntennaIqRequest request{m_askedMhz, kSecondWidthMhz, m_second->rxAntenna(),
                                   m_secondGain, m_channels[1]};
    const QPointer<DiversityModel> alive(this);
    const auto ready = [alive, run = m_run](const RadioControlReply& reply, const QString& sourceId) {
        if (!alive || run != alive->m_run || !alive->m_on) { return; }
        if (reply.kind != RadioControlReply::Kind::Accepted) {
            alive->letGo(tr("The radio gave no IQ for the second antenna."));
            return;
        }
        alive->secondReady(sourceId);
    };
    if (m_radio.backend()->requestAntennaIq(request, ready) == ReceiveDispatch::Unsupported) {
        letGo(tr("The radio gave no IQ for the second antenna."));
    }
}

void DiversityModel::secondReady(const QString& sourceId)
{
    m_secondHeld = true;
    if (!m_leases[1]->acquire(sourceId, [](const QString&, int) { return true; })) {
        letGo(tr("DAX IQ %1 could not be started.").arg(m_channels[1]));
        return;
    }
    if (m_slice && !m_slice->escEnabled()) {
        m_writing = true;
        setEsc(*m_slice, true);
        m_writing = false;
    }
    // Moved meanwhile.
    if (m_askedMhz != m_centerMhz) { m_radio.backend()->retuneAntennaIq(m_centerMhz); }
    if (m_pan && m_pan->centerMhz() != m_centerMhz) { spotChanged(); } else { beginSpot(); }
    emit changed();
}

// Both antennas on one center, or their samples don't compare.
bool DiversityModel::followCenter(double centerMhz)
{
    if (!m_on || centerMhz == m_centerMhz) { return m_on; }
    if (onOtherBand(m_centerMhz, centerMhz)) {
        letGo(tr("The band was changed."));
        return false;
    }
    m_centerMhz = centerMhz;
    // Also while it is set up.
    if (m_radio.backend()->retuneAntennaIq(m_centerMhz) != ReceiveDispatch::Unsupported) { m_askedMhz = m_centerMhz; }
    return true;
}

void DiversityModel::spotChanged()
{
    if (!m_on || !m_slice || !m_pan) { return; }
    // The slice says so before the radio is told, and the panadapter follows
    // when it doesn't show that frequency. The radio may move it by itself.
    if (std::abs(m_slice->frequency() - m_centerMhz) > m_pan->bandwidthMhz() / 2.0
        && BandSettings::bandForFrequency(m_slice->frequency()) != BandSettings::bandForFrequency(m_centerMhz)) {
        letGo(tr("The band was changed."));
        return;
    }
    if (!followCenter(m_pan->centerMhz())) { return; }
    const int rate = wantedRate();
    if ((rate == 0) != m_tooFar) {
        m_tooFar = rate == 0;
        emit changed();
    }
    // Not under a measurement of TX Linearity: tick() does it afterwards.
    if (rate != 0 && rate != m_rate && !(isShared() && m_radio.isRadioTransmitting())) {
        m_rate = rate;
        m_heardMs[0] = m_heardMs[1] = m_clock.elapsed();
        setRate(rate);
    }
    beginSpot();
}

void DiversityModel::beginSpot(std::optional<EscAutopilot::Setting> start)
{
    // Without the linked slice the next tick lets go.
    if (!m_on || !m_secondHeld || !m_slice || !m_second) { return; }
    // Then nothing is set or recalled yet, and it begins again afterwards.
    m_stale = m_held || away() || m_radio.profileLoadRadioStateWritesHeld() || m_radio.isRadioTransmitting();
    m_feedFromMs = m_clock.elapsed() + kMovingMs;
    // After a test setting the worker still knows what to go back to.
    EscAutopilot::Setting current = m_testing
        ? m_kept : EscAutopilot::Setting{m_phase.wanted(), m_gain.wanted(), m_secondAlone};
    m_kept = current;
    const auto recalled = recall();
    const auto remembered = recalled ? recalled : start;
    if (remembered) { current = *remembered; }
    if ((m_testing || remembered) && !m_held) { apply(current, false); }
    if (!m_on || !m_slice) { return; }
    const EscAutopilot::Spot spot{static_cast<double>(m_rate), offsetHz() + m_slice->filterLow(),
                                  offsetHz() + m_slice->filterHigh(), offsetHz()};
    ++m_run;  // what the worker still says is about the old spot
    m_fresh.reset();
    m_state = EscAutopilot::State::Settling;
    m_comparing = false;
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, run = m_run, spot, current, held = m_held || m_tooFar] {
        worker->start(run);
        worker->begin(run, spot, current, held);
    });
    emit changed();
}

void DiversityModel::tick()
{
    if (!m_on) { return; }
    if (!m_slice || !m_second || !m_pan || !m_radio.isConnected()) {
        letGo(m_radio.isConnected() ? tr("The slice was closed.") : tr("The radio disconnected."));
        return;
    }
    if (!m_slice->isDiversityParent() || m_slice->panId() != m_pan->panId()) {
        letGo(tr("DIV was turned off."));
        return;
    }
    if (externalReceiverOn(m_slice->panId())) {
        letGo(tr("A KiwiSDR plays on this panadapter."));
        return;
    }
    if (m_secondHeld && escByOthers()) {
        letGo(m_secondAlone ? tr("ESC was turned on by hand.") : tr("ESC was turned off."));
        return;
    }
    const bool writesHeld = m_radio.profileLoadRadioStateWritesHeld();
    m_lent = away();
    const bool hold = writesHeld || m_lent || m_radio.isRadioTransmitting();
    m_stale = m_stale || writesHeld;
    m_stayedAway = m_stayedAway || m_lent;
    if (!hold && std::exchange(m_stayedAway, false)
        && (m_panGain != m_pan->rfGain() || m_mainAntenna != m_slice->rxAntenna()
            || m_panAntenna != m_pan->rxAntenna())) {
        // It came back otherwise than it was.
        m_panGain = m_pan->rfGain();
        m_mainAntenna = m_slice->rxAntenna();
        m_panAntenna = m_pan->rxAntenna();
        if (m_panAntenna == m_second->rxAntenna()) {
            letGo(tr("Both receivers are on %1.").arg(m_panAntenna));
            return;
        }
        m_stale = true;
    }
    if (hold != m_held || (!hold && m_stale && m_secondHeld)) {  // or held only between two ticks
        m_held = hold;
        if (!hold && m_stale) {
            // The radio took no new center meanwhile.
            if (m_secondHeld) { m_radio.backend()->retuneAntennaIq(m_centerMhz); }
            beginSpot();
        } else {
            QMetaObject::invokeMethod(m_worker, [worker = m_worker, run = m_run, held = hold || m_tooFar] {
                worker->hold(run, held);
            });
        }
        emit changed();
    }
    if (!hold && m_secondHeld) {
        followSharing();
        if (!m_on) { return; }
    }
    const qint64 now = m_clock.elapsed();
    if (hold || !m_secondHeld) { m_heardMs[0] = m_heardMs[1] = now; }
    if (now - std::min(m_heardMs[0], m_heardMs[1]) < kTickMs) { m_unusable.clear(); }
    for (const qint64 heard : m_heardMs) {
        if (now - heard > kSilentMs) {
            letGo(m_unusable.isEmpty() ? tr("No IQ came from the radio.") : m_unusable);
            return;
        }
    }
    if (m_worker->behindMs() > kBehindMs) {
        letGo(tr("This computer can't keep up with it."));
        return;
    }
    if (m_secondAlone) {
        keepSound();
        if (!m_on) { return; }
    }
    followBeam();  // before the setting is learned for this direction
    if (m_on) { sample(); }
}

void DiversityModel::apply(const EscAutopilot::Setting& setting, bool test)
{
    if (!m_slice || escByOthers()) { return; }
    // Away, TX Linearity has muted the slices, which is not the operator's choice.
    if (m_radio.profileLoadRadioStateWritesHeld() || m_radio.isRadioTransmitting() || away()) {
        m_stale = true;  // starts over once that is done
        return;
    }
    m_testing = test;
    if (!test) { m_kept = setting; }
    sendEsc(setting.phaseRad, setting.gain);
    playSecond(setting.second);
}

QString DiversityModel::panId() const
{
    return m_on && m_pan ? m_pan->panId() : QString();
}

void DiversityModel::setSecondShown(bool on)
{
    if (on == m_secondShown || !m_radio.backend() || (on && (!canShowSecond() || !m_pan))) { return; }
    if (on) {
        if (m_radio.backend()->showAntennaIq(m_pan->panId(), m_pan->waterfallId()) != ReceiveDispatch::Dispatched) { return; }
    } else {
        m_radio.backend()->showAntennaIq({}, {});
    }
    m_secondShown = on;
    m_wasShown = m_wasShown || on;
    noteBorrowed();  // it is as wide as the panadapter now
    emit changed();
}

void DiversityModel::makeWayForExternalReceiver(const QString& panId)
{
    if (m_on && m_pan && m_pan->panId() == panId) { letGo(tr("A KiwiSDR plays on this panadapter.")); }
}

bool DiversityModel::canCompare() const
{
    const Activity now = activity();
    return m_latest && (now == Activity::Steering || now == Activity::NoSignal);
}

void DiversityModel::setComparing(bool on)
{
    if (on && !canCompare()) { return; }
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, run = m_run, on] { worker->compare(run, on); });
}

void DiversityModel::playSecond(bool on)
{
    if (on == m_secondAlone || !m_slice || (on && !m_second) || !m_radio.isConnected()) { return; }
    const QPointer<SliceModel> main = m_slice;
    const QPointer<SliceModel> second = m_second;
    m_writing = true;
    if (on) {
        m_soundPan = main->audioPan();
        m_soundMuted = main->audioMute();  // by the operator: then nothing plays
        m_secondAlone = true;
        if (!noteBorrowed()) {  // a crash would leave the main slice muted
            m_secondAlone = false;
            m_writing = false;
            letGo(tr("The settings can't be written, so a crash could leave the radio changed."));
            return;
        }
        main->setAudioMute(true);
        if (main) { setEsc(*main, false); }
    } else {
        m_secondAlone = false;
        playMain(main, second);
        noteBorrowed();
    }
    m_writing = false;
    m_soundUntilMs = m_clock.elapsed() + kEchoMs;
    keepSound();
    emit changed();
}

void DiversityModel::playMain(SliceModel* mainSlice, SliceModel* secondSlice)
{
    const QPointer<SliceModel> main = mainSlice;
    const QPointer<SliceModel> second = secondSlice;
    // With a KiwiSDR ESC stays off, and its sound is not ours to mute.
    const bool external = externalReceiverOn(main->panId());
    if (second && !second->externalReceiveReplacementActive()) { second->setAudioMute(true); }
    if (main && second && main->isDiversityParent() && !external) { setEsc(*main, true); }
    if (main) { main->setAudioMute(m_soundMuted); }
    if (main) { correctOnce(main); }
}

void DiversityModel::setEsc(SliceModel& main, bool on)
{
    m_escUntilMs = m_clock.elapsed() + kEscEchoMs;
    m_settingEsc = true;
    main.setEscEnabled(on);
    m_settingEsc = false;
}

void DiversityModel::playBoth(SliceModel* mainSlice, SliceModel* secondSlice)
{
    const QPointer<SliceModel> main = mainSlice;
    const QPointer<SliceModel> second = secondSlice;
    if (!second || !main->isDiversityParent() || externalReceiverOn(main->panId())) {
        playMain(main, second);
        return;
    }
    m_writing = true;
    m_soundPan = 0;
    main->setAudioMute(m_soundMuted);
    if (main) { main->setAudioPan(0); }
    if (main && second) { second->setAudioGain(main->audioGain()); }
    if (second) { second->setAudioMute(m_soundMuted); }
    if (second) { second->setAudioPan(100); }
    m_writing = false;
    if (!main || m_clock.elapsed() >= m_soundUntilMs) { return; }
    correctOnce(main);  // what the radio says of ESC going off may still come
    soundAfterEsc(main);
}

bool DiversityModel::escByOthers() const
{
    return m_slice->escEnabled() == m_secondAlone && m_clock.elapsed() >= m_escUntilMs;
}

void DiversityModel::correctOnce(SliceModel* main)
{
    // The radio's word on turning ESC on comes after our settings but is from
    // before them: muted, and in the middle. It says no more after that, also
    // when Auto ESC is off by then.
    auto* late = new QObject(this);
    m_soundLate = late;
    QTimer::singleShot(1000, late, &QObject::deleteLater);
    const QPointer<SliceModel> slice = main;
    if (!m_soundMuted) {
        connect(main, &SliceModel::audioMuteChanged, late, [slice, done = false](bool now) mutable {
            if (slice && !done && now) { done = true; slice->setAudioMute(false); }
        });
    }
    connect(main, &SliceModel::audioPanChanged, late, [this, slice, done = false](int now) mutable {
        if (!slice || done || now == m_soundPan) { return; }
        done = true;
        m_matching = true;
        const auto written = qScopeGuard([this] { m_matching = false; });
        slice->setAudioPan(m_soundPan);
    });
}

void DiversityModel::keepSound()
{
    // Turning ESC off, the radio sets mute, level and pan of both. Once that
    // has settled, a change is the operator's.
    if (m_writing || !m_on || !m_secondAlone || !m_slice || !m_second) { return; }
    // TX Linearity mutes the slices meanwhile, also while another station transmits.
    if (away() || m_radio.isRadioTransmitting()) {
        const qint64 now = m_clock.elapsed();
        if (now < m_soundUntilMs) { m_soundUntilMs = now + kEchoMs; }
        return;
    }
    const QPointer<SliceModel> main = m_slice;
    const QPointer<SliceModel> second = m_second;
    if (externalReceiverOn(main->panId())) { return; }  // the next tick lets go
    if (m_clock.elapsed() >= m_soundUntilMs) {
        if (!main->audioMute()) {
            m_soundMuted = false;
            letGo(tr("The main slice was unmuted."));
        } else if (second->audioMute() != m_soundMuted) {
            m_soundMuted = second->audioMute();
            noteBorrowed();
        }
        return;
    }
    m_writing = true;
    if (!main->audioMute()) { main->setAudioMute(true); }
    if (second && second->audioPan() != m_soundPan) { second->setAudioPan(m_soundPan); }
    if (main && second && second->audioGain() != main->audioGain()) { second->setAudioGain(main->audioGain()); }
    if (second && second->audioMute() != m_soundMuted) { second->setAudioMute(m_soundMuted); }
    m_writing = false;
}

void DiversityModel::EscValue::forgetOld(qint64 nowMs)
{
    while (!sent.isEmpty() && nowMs - sent.first().atMs >= kEchoMs) { reported = sent.takeFirst().value; }
}

void DiversityModel::EscValue::send(double value, qint64 nowMs)
{
    forgetOld(nowMs);
    sent.append({value, nowMs});
}

// The radio answers each setting with both values, in order: the answer to a new
// phase still has the gain from before, and the next one the new gain. Once that
// has come, the gain from before is somebody else's.
bool DiversityModel::EscValue::isOurs(double value, qint64 nowMs)
{
    forgetOld(nowMs);
    if (std::abs(value - reported) < kSame) { return true; }
    const auto it = std::find_if(sent.cbegin(), sent.cend(),
                                 [value](const Write& w) { return std::abs(w.value - value) < kSame; });
    if (it == sent.cend()) { return false; }
    reported = it->value;
    sent.erase(sent.cbegin(), it + 1);
    return true;
}

// The slice can still have a value from before, when the radio is about to take
// the one we sent after it.
void DiversityModel::sendEsc(double phaseRad, double gain)
{
    const QPointer<SliceModel> slice = m_slice;
    const bool phaseLate = std::abs(slice->escPhaseShift() - m_phase.wanted()) >= kSame;
    const bool gainLate = std::abs(slice->escGain() - m_gain.wanted()) >= kSame;
    const qint64 now = m_clock.elapsed();
    m_phase.send(phaseRad, now);
    m_gain.send(gain, now);
    m_writing = true;
    slice->setEscPhaseShift(static_cast<float>(phaseRad), phaseLate);
    if (slice) { slice->setEscGain(static_cast<float>(gain), gainLate); }
    m_writing = false;
}

void DiversityModel::escChangedByHand()
{
    m_testing = false;  // theirs stays
    letGo(m_radio.profileLoadRadioStateWritesHeld() ? tr("A profile changed ESC.")
                                                    : tr("ESC was changed by hand."));
}

void DiversityModel::stop(bool escStaysOff)
{
    if (!m_on) { return; }
    const int panChannel = m_leases[0] ? m_leases[0]->panChannel : 0;
    // While a profile loads the radio would be told nothing.
    const bool later = m_radio.isConnected() && m_radio.profileLoadRadioStateWritesHeld();
    if (later) {
        m_owed = Owed{m_slice, m_second, nullptr, m_channels[0], panChannel, m_secondAlone, escStaysOff, m_testing && m_slice,
                      static_cast<float>(m_phase.wanted()), static_cast<float>(m_gain.wanted()), m_kept};
        m_secondAlone = false;
        m_payBack.start();
    }
    // A setting that was only a test doesn't stay.
    // Also while transmitting: nothing comes after this.
    if (m_testing && m_slice && m_radio.isConnected() && !later) {
        sendEsc(m_kept.phaseRad, m_kept.gain);
    }
    if (escStaysOff && m_secondAlone && m_slice && m_radio.isConnected()) {
        m_secondAlone = false;
        playBoth(m_slice, m_second);
    }
    playSecond(false);
    storeLearned();
    m_recalled = false;
    m_on = false;
    ++m_run;
    m_tick.stop();
    delete std::exchange(m_links, nullptr);
    // Unless the operator has put it on another channel meanwhile.
    // TX Linearity goes on with it, unless the radio has ended it.
    const bool held = m_leases[0] && m_leases[0]->isHeld();
    const int panChannelNow = m_pan ? m_pan->daxiqChannel() : 0;
    const int ours = m_channels[0];
    const bool oursOnPan = !isShared() && m_pan && (panChannelNow == ours || (panChannelNow == 0 && held));
    for (int i = 0; i < 2; ++i) {
        if (m_leases[i].use_count() == 1) {
            m_leases[i]->release();
            DaxIqModel& iq = m_radio.daxIqModel();
            if (iq.requestedSampleRate(m_channels[i]) == m_leases[i]->rates.set) {  // else the operator chose another
                iq.setSampleRate(m_channels[i], m_leases[i]->rates.before);
            }
        }
        m_leases[i].reset();
        m_channels[i] = 0;
    }
    if (m_radio.backend()) { m_radio.backend()->releaseAntennaIq(); }
    if (later) {
        if (oursOnPan) { m_owed->pan = m_pan; }
    } else if (oursOnPan && m_radio.isConnected()) {
        givePanBack(m_pan, ours, panChannel);
    }
    // Cut off, nothing went back: the note stays for the next connection.
    if (m_radio.isConnected() && !later) { forgetBorrowed(); }
    m_latest.reset();
    m_fresh.reset();
    m_secondAlone = false;
    m_soundUntilMs = 0;
    m_escUntilMs = 0;
    m_secondHeld = false;
    m_secondShown = false;  // the picture went with the IQ
    m_testing = false;
    m_comparing = false;
    m_held = false;
    m_tooFar = false;
    m_state.reset();
    m_gainDb.reset();
    m_slice.clear();
    m_second.clear();
    m_pan.clear();
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, run = m_run] { worker->start(run); });
}

// The end of the stream may put the panadapter on its channel once more.
void DiversityModel::givePanBack(PanadapterModel* given, int channel, int back)
{
    m_radio.requestPanIqBinding(given, back);
    if (back == channel) { return; }
    auto* late = new QObject(this);
    m_panLate = late;
    QTimer::singleShot(3000, late, &QObject::deleteLater);
    const auto again = [this, late, pan = QPointer(given), channel, back] {
        const DaxIqModel& iq = m_radio.daxIqModel();
        if (m_panLate != late || !pan || pan->daxiqChannel() != channel
            || iq.stream(channel).exists || iq.createPending(channel)) {
            return;
        }
        m_panLate.clear();
        late->deleteLater();
        m_radio.requestPanIqBinding(pan, back);
    };
    connect(given, &PanadapterModel::daxiqChannelChanged, late, again);
    connect(&m_radio.daxIqModel(), &DaxIqModel::streamChanged, late, [again, channel](int changed) {
        if (changed == channel) { again(); }
    });
}

std::optional<double> DiversityModel::heading() const
{
    return m_heading && m_slice ? m_heading(BandSettings::bandForFrequency(m_slice->frequency())) : std::nullopt;
}

std::optional<EscAutopilot::Setting> DiversityModel::recall()
{
    // Only on coming to another band: within one, what is set now is newer.
    const QString place = EscMemory::place(m_slice->frequency(), m_mainAntenna, m_second->rxAntenna());
    if (place == m_place) { return std::nullopt; }
    if (m_held || away() || m_radio.profileLoadRadioStateWritesHeld() || m_radio.isRadioTransmitting()) {
        return std::nullopt;
    }
    storeLearned();
    m_place = place;
    m_beam = heading();
    m_turning = false;
    m_recalled = false;
    if (place.isEmpty() || !m_scope.hasRadioIdentity()) { return std::nullopt; }
    int schema = 0;
    const EscMemory memory(m_scope.featureExact(EscMemory::kFeature, &schema));
    if (schema > EscMemory::kSchema) { return std::nullopt; }
    const auto entry = memory.recall(place, heading());
    if (!entry) { return std::nullopt; }
    m_recalled = true;
    return EscAutopilot::Setting{entry->phaseRad, entry->gain, entry->second};
}

void DiversityModel::learn()
{
    if (m_place.isEmpty() || m_turning || m_held || m_testing || m_comparing || activity() != Activity::Steering
        || m_clock.elapsed() - m_steeringSinceMs < kLearnMs) {
        return;
    }
    m_learned = Learned{m_place, heading() ? m_beam : std::nullopt,
                        {m_kept.phaseRad, m_kept.gain, m_kept.second}};
}

void DiversityModel::followBeam()
{
    const auto now = heading();
    if (!now || !m_beam) {
        if (now) { m_beam = now; }
        m_turning = false;
        return;
    }
    if (!m_turning) {
        if (EscMemory::apart(*now, *m_beam) <= EscMemory::kSameHeading) { return; }
        storeLearned();  // it belongs to the direction it leaves
        m_turning = true;
        m_turnedTo = *now;
        m_turnedMs = m_clock.elapsed();
        return;
    }
    if (EscMemory::apart(*now, m_turnedTo) > kBeamStill) {
        m_turnedTo = *now;
        m_turnedMs = m_clock.elapsed();
        return;
    }
    if (m_clock.elapsed() - m_turnedMs < kBeamStillMs || m_held || m_testing || m_comparing) { return; }
    const double turned = EscMemory::apart(*now, *m_beam);
    m_turning = false;
    m_beam = now;
    m_steeringSinceMs = m_clock.elapsed();
    if (turned <= EscMemory::kSameHeading || m_place.isEmpty() || !m_scope.hasRadioIdentity()) { return; }
    int schema = 0;
    const EscMemory memory(m_scope.featureExact(EscMemory::kFeature, &schema));
    if (schema > EscMemory::kSchema) { return; }
    // After a short turn the direction it came from is near as well.
    const auto entry = memory.recallNear(m_place, *now, turned > EscMemory::kNearHeading ? EscMemory::kNearHeading
                                                                                        : EscMemory::kSameHeading);
    if (!entry) { return; }
    m_recalled = true;
    beginSpot(EscAutopilot::Setting{entry->phaseRad, entry->gain, entry->second});
}

void DiversityModel::storeLearned()
{
    const auto learned = std::exchange(m_learned, std::nullopt);
    if (!learned || !m_scope.hasRadioIdentity()) { return; }
    int schema = 0;
    EscMemory memory(m_scope.featureExact(EscMemory::kFeature, &schema));
    if (schema > EscMemory::kSchema || !memory.remember(learned->place, learned->heading, learned->entry)) { return; }
    if (!m_scope.setFeature(EscMemory::kFeature, EscMemory::kSchema, memory.document())) {
        qCWarning(lcProtocol) << "Auto ESC: could not store the setting that worked";
        return;
    }
    AppSettings::instance().save();
}

QJsonObject DiversityModel::borrowed() const
{
    return {{QStringLiteral("antenna"), m_second->rxAntenna()}, {QStringLiteral("centerMhz"), m_centerMhz},
            {QStringLiteral("iqChannel"), m_channels[1]}, {QStringLiteral("mainIqChannel"), m_channels[0]},
            {QStringLiteral("mainPanAntenna"), m_panAntenna},
            {QStringLiteral("mainAntenna"), m_mainAntenna},
            {QStringLiteral("mainMhz"), m_slice->frequency()},
            {QStringLiteral("mainMuted"), m_secondAlone && !m_soundMuted},
            {QStringLiteral("anyWidth"), m_wasShown}};
}

bool DiversityModel::noteBorrowed()
{
    const RadioSettingsScope scope = m_radio.settingsScope();
    if (!scope.hasRadioIdentity() || !m_second || !m_slice || !m_pan) { return true; }
    int schema = 0;
    scope.featureExact(kFeature, &schema);
    const QJsonObject note = borrowed();
    if (schema > kSchema || !scope.setFeature(kFeature, kSchema, note)) {  // a newer version's, or read-only
        qCWarning(lcProtocol) << "Auto ESC: could not store what it borrows from the radio";
        return false;
    }
    m_noted = note;
    AppSettings::instance().save();
    return true;
}

bool DiversityModel::forgetBorrowed()
{
    const RadioSettingsScope scope = m_radio.settingsScope();
    int schema = 0;
    if (!scope.hasRadioIdentity() || scope.featureExact(kFeature, &schema).isEmpty()) { return true; }
    if (schema > kSchema || !scope.setFeature(kFeature, kSchema, {})) {
        qCWarning(lcProtocol) << "Auto ESC: could not clear the note of what it borrowed";
        return false;
    }
    AppSettings::instance().save();
    return true;
}

void DiversityModel::keepNoteCurrent()
{
    if (!m_second || !m_slice || !m_pan) { return; }
    const QJsonObject now = borrowed();
    // Not at every step of the tuning knob. An old note matches nothing.
    if (now == m_seenNote && now != m_noted) { noteBorrowed(); }
    m_seenNote = now;
}

void DiversityModel::giveBackLeftovers()
{
    if (m_on || !m_radio.isConnected()) { return; }
    const RadioSettingsScope scope = m_radio.settingsScope();
    int schema = 0;
    const QJsonObject note = scope.hasRadioIdentity() ? scope.featureExact(kFeature, &schema) : QJsonObject{};
    // Once, whatever it finds: otherwise it would come again at each connection.
    if (note.isEmpty() || schema > kSchema || !forgetBorrowed()) { return; }
    const auto text = [&note](const char* key) { return note[QLatin1String(key)].toString(); };
    const auto at = [&note](const char* key, double mhz) {
        return std::abs(mhz - note[QLatin1String(key)].toDouble()) < 1.0e-6;
    };
    // Only what is as it was left in every way, and only if nothing else is.
    const auto only = [](const auto& all, const auto& is) {
        const auto first = std::find_if(all.cbegin(), all.cend(), is);
        return first != all.cend() && std::find_if(std::next(first), all.cend(), is) == all.cend()
            ? *first : nullptr;
    };
    const QList<PanadapterModel*> pans = m_radio.panadapters();
    const QList<SliceModel*> slices = m_radio.slices();
    const int channel = note[QStringLiteral("mainIqChannel")].toInt();
    PanadapterModel* const main = only(pans, [&](const PanadapterModel* pan) {
        return channel > 0 && pan->daxiqChannel() == channel && at("centerMhz", pan->centerMhz())
            && pan->rxAntenna() == text("mainPanAntenna");
    });
    if (main && !m_radio.daxIqModel().stream(channel).exists) { m_radio.requestPanIqBinding(main, 0); }
    PanadapterModel* const second = only(pans, [&](const PanadapterModel* pan) {
        return std::none_of(slices.cbegin(), slices.cend(),
                            [pan](const SliceModel* slice) { return slice->panId() == pan->panId(); })
            && pans.size() > 1 && pan->rxAntenna() == text("antenna") && at("centerMhz", pan->centerMhz())
            && (note[QStringLiteral("anyWidth")].toBool() || std::abs(pan->bandwidthMhz() - kSecondWidthMhz) < 1.0e-6)
            && (pan->daxiqChannel() == 0 || pan->daxiqChannel() == note[QStringLiteral("iqChannel")].toInt());
    });
    if (second) {
        qCInfo(lcProtocol) << "Auto ESC: removing the panadapter left from last time" << second->panId();
        m_radio.removePanadapter(second->panId());
    }
    if (!note[QStringLiteral("mainMuted")].toBool()) { return; }
    SliceModel* const muted = only(slices, [&](SliceModel* slice) {
        const SliceModel* linked = slice->isDiversityParent() && slice->audioMute() ? partner(*slice) : nullptr;
        return linked && at("mainMhz", slice->frequency()) && slice->rxAntenna() == text("mainAntenna")
            && linked->rxAntenna() == text("antenna");
    });
    if (muted) {
        partner(*muted)->setAudioMute(true);
        muted->setAudioMute(false);
    }
}

void DiversityModel::giveBackOwed()
{
    if (m_owed && m_radio.isConnected() && m_radio.profileLoadRadioStateWritesHeld()) { return; }
    m_payBack.stop();
    const auto owed = std::exchange(m_owed, std::nullopt);
    if (!owed || !m_radio.isConnected()) { return; }
    // What the profile has changed is the operator's.
    const QPointer<SliceModel> main = owed->main;
    if (main && owed->test && std::abs(main->escPhaseShift() - owed->phaseRad) < kSame
        && std::abs(main->escGain() - owed->gain) < kSame) {
        main->setEscPhaseShift(static_cast<float>(owed->kept.phaseRad));
        if (main) { main->setEscGain(static_cast<float>(owed->kept.gain)); }
    }
    if (main && owed->alone && main->audioMute() && !main->escEnabled()) {
        owed->both ? playBoth(main, owed->second) : playMain(main, owed->second);
    }
    if (owed->pan && !m_radio.daxIqModel().stream(owed->channel).exists
        && (owed->pan->daxiqChannel() == 0 || owed->pan->daxiqChannel() == owed->channel)) {
        m_radio.requestPanIqBinding(owed->pan, owed->panChannel);
    }
    forgetBorrowed();
    emit changed();
}

void DiversityModel::letGo(const QString& why)
{
    if (!m_on) { return; }
    qCInfo(lcProtocol) << "Auto ESC off:" << why;
    stop();
    m_note = why;
    emit changed();
}

} // namespace AetherSDR

#include "DiversityModel.moc"
