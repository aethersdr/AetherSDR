#include "PassiveAmpModel.h"

#include "core/PeripheralSettings.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

bool positiveFinite(double v)
{
    return std::isfinite(v) && v > 0.0;
}

double jsonDouble(const QJsonObject& obj, const char* key, double def)
{
    const QJsonValue v = obj.value(QLatin1String(key));
    return v.isDouble() ? v.toDouble() : def;
}

}  // namespace

QString passiveAmpGainSourceKey(PassiveAmpGainSource source)
{
    switch (source) {
    case PassiveAmpGainSource::NotEntered: return QStringLiteral("notEntered");
    case PassiveAmpGainSource::Datasheet: return QStringLiteral("datasheet");
    case PassiveAmpGainSource::User:      return QStringLiteral("user");
    case PassiveAmpGainSource::Measured:  return QStringLiteral("measured");
    }
    return QStringLiteral("user");
}

std::optional<PassiveAmpGainSource> passiveAmpGainSourceFromKey(const QString& key)
{
    if (key == QLatin1String("notEntered")) { return PassiveAmpGainSource::NotEntered; }
    if (key == QLatin1String("datasheet")) { return PassiveAmpGainSource::Datasheet; }
    if (key == QLatin1String("user"))      { return PassiveAmpGainSource::User; }
    if (key == QLatin1String("measured"))  { return PassiveAmpGainSource::Measured; }
    return std::nullopt;
}

QJsonObject PassiveAmpGain::toJson() const
{
    QJsonObject obj;
    obj[QStringLiteral("Db")] = db;
    obj[QStringLiteral("Source")] = passiveAmpGainSourceKey(source);
    if (date.isValid()) {
        obj[QStringLiteral("Date")] = date.toString(Qt::ISODate);
    }
    return obj;
}

std::optional<PassiveAmpGain> PassiveAmpGain::fromJson(const QJsonValue& value)
{
    if (!value.isObject()) {
        return std::nullopt;
    }
    const QJsonObject obj = value.toObject();
    const QJsonValue db = obj.value(QStringLiteral("Db"));
    if (!db.isDouble()) {
        return std::nullopt;
    }
    PassiveAmpGain g;
    g.source = passiveAmpGainSourceFromKey(obj.value(QStringLiteral("Source")).toString())
                   .value_or(PassiveAmpGainSource::User);
    if (g.source == PassiveAmpGainSource::NotEntered) {
        return PassiveAmpGain{};
    }
    g.db = db.toDouble();
    g.date = QDate::fromString(obj.value(QStringLiteral("Date")).toString(), Qt::ISODate);
    return g;
}

const QStringList& passiveAmpBandKeys()
{
    static const QStringList keys = {
        QStringLiteral("160m"), QStringLiteral("80m"), QStringLiteral("60m"),
        QStringLiteral("40m"), QStringLiteral("30m"), QStringLiteral("20m"),
        QStringLiteral("17m"), QStringLiteral("15m"), QStringLiteral("12m"),
        QStringLiteral("10m"), QStringLiteral("6m"),
    };
    return keys;
}

QString passiveAmpBandForMhz(double mhz)
{
    // The same broad windows the KPA500 band classifier uses.
    struct Window {
        double lowMhz;
        double highMhz;
        const char* key;
    };
    static constexpr Window kWindows[] = {
        {1.5, 2.5, "160m"},   {3.0, 4.5, "80m"},    {5.0, 5.6, "60m"},
        {6.5, 7.5, "40m"},    {9.8, 10.4, "30m"},   {13.5, 14.8, "20m"},
        {17.5, 18.5, "17m"},  {20.5, 21.8, "15m"},  {24.5, 25.3, "12m"},
        {27.5, 30.0, "10m"},  {49.0, 55.0, "6m"},
    };
    if (!std::isfinite(mhz)) {
        return {};
    }
    for (const Window& w : kWindows) {
        if (mhz >= w.lowMhz && mhz <= w.highMhz) {
            return QLatin1String(w.key);
        }
    }
    return {};
}

QString passiveAmpNoGainReason()
{
    return QStringLiteral("No gain entered: choose a preset or enter the gain");
}

QString passiveAmpNotTiedReason()
{
    return QStringLiteral("Not tied to a radio: choose Use with the connected radio in Peripherals");
}

QString passiveAmpUnmeteredReason(const QString& output)
{
    return QStringLiteral("Not measured on %1: the radio cannot measure its drive there")
        .arg(output.isEmpty() ? QStringLiteral("this output") : output);
}

QString PassiveAmpConfig::invalidReason() const
{
    if (!positiveFinite(nominalWatts)) {
        return QStringLiteral("Nominal output must be above 0 W");
    }
    if (!positiveFinite(maxOutputWatts) || maxOutputWatts < nominalWatts) {
        return QStringLiteral("Maximum output must be at least the nominal output");
    }
    if (!positiveFinite(maxInputWatts)) {
        return QStringLiteral("Maximum input must be above 0 W");
    }
    if (defaultGain.entered() && !positiveFinite(defaultGain.db)) {
        return QStringLiteral("Gain must be above 0 dB");
    }
    for (auto it = bandGain.cbegin(); it != bandGain.cend(); ++it) {
        if (!positiveFinite(it.value().db)) {
            return QStringLiteral("Gain on %1 must be above 0 dB").arg(it.key());
        }
    }
    for (auto it = bandNominalWatts.cbegin(); it != bandNominalWatts.cend(); ++it) {
        if (!positiveFinite(it.value())) {
            return QStringLiteral("Nominal output on %1 must be above 0 W").arg(it.key());
        }
        if (it.value() > maxOutputWatts) {
            return QStringLiteral("Nominal output on %1 is above the maximum output").arg(it.key());
        }
    }
    return {};
}

bool PassiveAmpConfig::coversBand(const QString& band) const
{
    return !band.isEmpty() && passiveAmpBandKeys().contains(band)
        && !uncoveredBands.contains(band);
}

PassiveAmpGain PassiveAmpConfig::gainForBand(const QString& band) const
{
    return bandGain.value(band, defaultGain);
}

bool PassiveAmpConfig::anyGainEntered() const
{
    if (defaultGain.entered()) {
        return true;
    }
    return std::any_of(bandGain.cbegin(), bandGain.cend(),
                       [](const PassiveAmpGain& g) { return g.entered(); });
}

double PassiveAmpConfig::nominalForBand(const QString& band) const
{
    return bandNominalWatts.value(band, nominalWatts);
}

QJsonObject PassiveAmpConfig::toJson() const
{
    QJsonObject obj;
    obj[QStringLiteral("Name")] = name;
    obj[QStringLiteral("PresetId")] = presetId;
    obj[QStringLiteral("NominalWatts")] = nominalWatts;
    obj[QStringLiteral("MaxOutputWatts")] = maxOutputWatts;
    obj[QStringLiteral("MaxInputWatts")] = maxInputWatts;
    if (defaultGain.entered()) {
        obj[QStringLiteral("DefaultGain")] = defaultGain.toJson();
    }
    QJsonObject bands;
    for (auto it = bandGain.cbegin(); it != bandGain.cend(); ++it) {
        bands[it.key()] = it.value().toJson();
    }
    obj[QStringLiteral("BandGain")] = bands;
    QJsonObject nominals;
    for (auto it = bandNominalWatts.cbegin(); it != bandNominalWatts.cend(); ++it) {
        nominals[it.key()] = it.value();
    }
    obj[QStringLiteral("BandNominalWatts")] = nominals;
    obj[QStringLiteral("UncoveredBands")] = QJsonArray::fromStringList(uncoveredBands);
    obj[QStringLiteral("InLine")] = inLine;
    obj[QStringLiteral("MeasureFromFeedback")] = measureFromFeedback;
    if (feedbackAttenuationDb) {
        obj[QStringLiteral("FeedbackAttenuationDb")] = *feedbackAttenuationDb;
    }
    if (feedbackPortLossDb) {
        obj[QStringLiteral("FeedbackPortLossDb")] = *feedbackPortLossDb;
    }
    if (samplerCouplingDb) {
        obj[QStringLiteral("SamplerCouplingDb")] = *samplerCouplingDb;
    }
    if (!radio.isEmpty()) {
        QJsonObject r;
        r[QStringLiteral("Family")] = radio.family;
        r[QStringLiteral("RadioId")] = radio.radioId;
        r[QStringLiteral("Name")] = radio.name;
        obj[QStringLiteral("Radio")] = r;
    }
    return obj;
}

PassiveAmpConfig PassiveAmpConfig::fromJson(const QJsonObject& obj)
{
    PassiveAmpConfig c;
    c.name = obj.value(QStringLiteral("Name")).toString();
    c.presetId = obj.value(QStringLiteral("PresetId")).toString();
    c.nominalWatts = jsonDouble(obj, "NominalWatts", c.nominalWatts);
    c.maxOutputWatts = jsonDouble(obj, "MaxOutputWatts", c.maxOutputWatts);
    c.maxInputWatts = jsonDouble(obj, "MaxInputWatts", c.maxInputWatts);
    if (const auto g = PassiveAmpGain::fromJson(obj.value(QStringLiteral("DefaultGain")))) {
        c.defaultGain = *g;
    }
    const QJsonObject bands = obj.value(QStringLiteral("BandGain")).toObject();
    for (auto it = bands.begin(); it != bands.end(); ++it) {
        if (!passiveAmpBandKeys().contains(it.key())) {
            continue;
        }
        if (const auto g = PassiveAmpGain::fromJson(it.value()); g && g->entered()) {
            c.bandGain.insert(it.key(), *g);
        }
    }
    const QJsonObject nominals = obj.value(QStringLiteral("BandNominalWatts")).toObject();
    for (auto it = nominals.begin(); it != nominals.end(); ++it) {
        if (passiveAmpBandKeys().contains(it.key()) && it.value().isDouble()) {
            c.bandNominalWatts.insert(it.key(), it.value().toDouble());
        }
    }
    for (const QJsonValue& v : obj.value(QStringLiteral("UncoveredBands")).toArray()) {
        const QString band = v.toString();
        if (passiveAmpBandKeys().contains(band) && !c.uncoveredBands.contains(band)) {
            c.uncoveredBands.append(band);
        }
    }
    c.inLine = obj.value(QStringLiteral("InLine")).toBool(true);
    c.measureFromFeedback = obj.value(QStringLiteral("MeasureFromFeedback")).toBool(false);
    if (const QJsonValue v = obj.value(QStringLiteral("FeedbackAttenuationDb")); v.isDouble()) {
        c.feedbackAttenuationDb = v.toInt();
    }
    if (const QJsonValue v = obj.value(QStringLiteral("FeedbackPortLossDb")); v.isDouble()) {
        c.feedbackPortLossDb = v.toDouble();
    }
    if (const QJsonValue v = obj.value(QStringLiteral("SamplerCouplingDb")); v.isDouble()) {
        c.samplerCouplingDb = v.toDouble();
    }
    // Settings without a radio stay unbound until the user ties them to one.
    const QJsonObject r = obj.value(QStringLiteral("Radio")).toObject();
    const QString radioId = r.value(QStringLiteral("RadioId")).toString();
    if (!radioId.isEmpty()) {
        c.radio = {r.value(QStringLiteral("Family")).toString(), radioId,
                   r.value(QStringLiteral("Name")).toString()};
    }
    return c;
}

bool PassiveAmpConfig::operator==(const PassiveAmpConfig& o) const
{
    QStringList a = uncoveredBands;
    QStringList b = o.uncoveredBands;
    a.sort();
    b.sort();
    return name == o.name && presetId == o.presetId && nominalWatts == o.nominalWatts
        && maxOutputWatts == o.maxOutputWatts && maxInputWatts == o.maxInputWatts
        && defaultGain == o.defaultGain && bandGain == o.bandGain
        && bandNominalWatts == o.bandNominalWatts && a == b
        && inLine == o.inLine && radio == o.radio
        && measureFromFeedback == o.measureFromFeedback
        && feedbackAttenuationDb == o.feedbackAttenuationDb
        && feedbackPortLossDb == o.feedbackPortLossDb && samplerCouplingDb == o.samplerCouplingDb;
}

std::optional<double> PassiveAmpGainLearner::observe(const QString& band, double referenceGainDb,
                                                     double gainDb)
{
    if (band.isEmpty() || !std::isfinite(gainDb) || !std::isfinite(referenceGainDb)) {
        return std::nullopt;
    }
    auto it = m_bands.find(band);
    if (it == m_bands.end()) {
        it = m_bands.insert(band, Band{referenceGainDb, gainDb, 0});
    }
    Band& b = it.value();
    if (std::fabs(gainDb - b.anchorDb) > kPlausibleDb) {
        return std::nullopt;
    }
    b.emaDb = b.n == 0 ? gainDb : b.emaDb + kAlpha * (gainDb - b.emaDb);
    ++b.n;
    if (b.n < kMinSamples) {
        return std::nullopt;
    }
    return std::round(b.emaDb * 10.0) / 10.0;
}

PassiveAmpEstimate estimatePassiveAmpOutput(const PassiveAmpConfig& config,
                                            const QString& band,
                                            double radioForwardWatts,
                                            std::optional<double> measuredWatts,
                                            std::optional<double> peakDriveWatts)
{
    PassiveAmpEstimate e;
    const double drive = std::isfinite(radioForwardWatts) ? std::max(0.0, radioForwardWatts) : 0.0;
    const double flagDrive = peakDriveWatts && std::isfinite(*peakDriveWatts)
        ? std::max(drive, *peakDriveWatts) : drive;
    if (!config.inLine) {
        e.unavailableReason = QStringLiteral("Bypassed");
        return e;
    }
    // The amplifier's input sees the drive on every band while it is in line.
    e.inputAboveMaximum = positiveFinite(config.maxInputWatts) && flagDrive > config.maxInputWatts;
    if (const QString why = config.invalidReason(); !why.isEmpty()) {
        e.unavailableReason = why;
        return e;
    }
    if (!config.anyGainEntered()) {
        e.unavailableReason = passiveAmpNoGainReason();
        return e;
    }
    if (band.isEmpty()) {
        e.unavailableReason = QStringLiteral("Transmit frequency is outside the amplifier's bands");
        return e;
    }
    if (!config.coversBand(band)) {
        e.unavailableReason = QStringLiteral("Not covered on %1").arg(band);
        return e;
    }
    e.gain = config.gainForBand(band);
    if (!e.gain.entered()) {
        e.unavailableReason = QStringLiteral("No gain entered for %1: enter its gain or a default gain").arg(band);
        return e;
    }
    e.available = true;
    if (measuredWatts && std::isfinite(*measuredWatts) && *measuredWatts >= 0.0) {
        e.measured = true;
        e.watts = *measuredWatts;
        e.overNominal = e.watts > config.nominalForBand(band);
        return e;
    }
    const double linearGain = std::pow(10.0, e.gain.db / 10.0);
    const double uncapped = drive * linearGain;
    e.saturated = flagDrive * linearGain > config.maxOutputWatts;
    e.watts = std::min(uncapped, config.maxOutputWatts);
    e.overNominal = e.watts > config.nominalForBand(band);
    return e;
}

QString PassiveAmpPreset::consistencyError() const
{
    if (id.isEmpty()) {
        return QStringLiteral("preset without an id");
    }
    if (displayName.isEmpty()) {
        return QStringLiteral("%1: no display name").arg(id);
    }
    if (const QString why = config.invalidReason(); !why.isEmpty()) {
        return QStringLiteral("%1: %2").arg(id, why);
    }
    if (provenanceKind != QLatin1String("datasheet") && provenanceKind != QLatin1String("measured")) {
        return QStringLiteral("%1: provenance kind must be datasheet or measured").arg(id);
    }
    if (provenanceSource.trimmed().isEmpty()) {
        return QStringLiteral("%1: provenance source is empty").arg(id);
    }
    if (!sourceUrl.startsWith(QLatin1String("https://"))) {
        return QStringLiteral("%1: sourceUrl must be an https link").arg(id);
    }
    if (gainKind == QLatin1String("derived")) {
        if (!positiveFinite(derivedDriveWatts) || !positiveFinite(derivedOutputWatts)) {
            return QStringLiteral("%1: a derived gain needs derivedFrom drive and output").arg(id);
        }
        const double derived = std::round(100.0 * std::log10(derivedOutputWatts / derivedDriveWatts)) / 10.0;
        if (std::fabs(derived - config.defaultGain.db) > 1e-9) {
            return QStringLiteral("%1: derived gain is %2 dB, not %3").arg(id).arg(derived).arg(config.defaultGain.db);
        }
    } else if (gainKind != QLatin1String("stated")) {
        return QStringLiteral("%1: gainKind must be stated or derived").arg(id);
    }
    for (auto it = config.bandGain.cbegin(); it != config.bandGain.cend(); ++it) {
        if (!config.coversBand(it.key())) {
            return QStringLiteral("%1: gain given for %2, which it does not cover").arg(id, it.key());
        }
    }
    for (auto it = config.bandNominalWatts.cbegin(); it != config.bandNominalWatts.cend(); ++it) {
        if (!config.coversBand(it.key())) {
            return QStringLiteral("%1: nominal given for %2, which it does not cover").arg(id, it.key());
        }
    }
    if (config.uncoveredBands.size() == passiveAmpBandKeys().size()) {
        return QStringLiteral("%1: covers no band").arg(id);
    }
    return {};
}

QVector<PassiveAmpPreset> parsePassiveAmpPresets(const QByteArray& json, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error) {
            *error = why;
        }
        return QVector<PassiveAmpPreset>{};
    };
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return fail(QStringLiteral("presets are not a JSON object: %1").arg(parseError.errorString()));
    }
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("schema")).toInt() != 1) {
        return fail(QStringLiteral("unsupported preset schema"));
    }
    QVector<PassiveAmpPreset> presets;
    QSet<QString> ids;
    for (const QJsonValue& entry : root.value(QStringLiteral("presets")).toArray()) {
        const QJsonObject p = entry.toObject();
        PassiveAmpPreset preset;
        preset.id = p.value(QStringLiteral("id")).toString();
        preset.displayName = p.value(QStringLiteral("displayName")).toString();
        const QJsonObject provenance = p.value(QStringLiteral("provenance")).toObject();
        preset.provenanceKind = provenance.value(QStringLiteral("kind")).toString();
        preset.provenanceSource = provenance.value(QStringLiteral("source")).toString();
        preset.sourceUrl = p.value(QStringLiteral("sourceUrl")).toString();
        preset.notes = p.value(QStringLiteral("notes")).toString();
        preset.gainKind = p.value(QStringLiteral("gainKind")).toString();
        const QJsonObject derivedFrom = p.value(QStringLiteral("derivedFrom")).toObject();
        preset.derivedDriveWatts = jsonDouble(derivedFrom, "driveWatts", 0.0);
        preset.derivedOutputWatts = jsonDouble(derivedFrom, "outputWatts", 0.0);
        const PassiveAmpGainSource source = preset.provenanceKind == QLatin1String("measured")
            ? PassiveAmpGainSource::Measured : PassiveAmpGainSource::Datasheet;

        PassiveAmpConfig& c = preset.config;
        c.presetId = preset.id;
        c.nominalWatts = jsonDouble(p, "nominalWatts", 0.0);
        c.maxOutputWatts = jsonDouble(p, "maxOutputWatts", 0.0);
        c.maxInputWatts = jsonDouble(p, "maxInputWatts", 0.0);
        c.defaultGain = {jsonDouble(p, "defaultGainDb", 0.0), source, QDate()};
        QStringList covered;
        for (const QJsonValue& v : p.value(QStringLiteral("coveredBands")).toArray()) {
            covered.append(v.toString());
        }
        for (const QString& band : covered) {
            if (!passiveAmpBandKeys().contains(band)) {
                return fail(QStringLiteral("%1: unknown band %2").arg(preset.id, band));
            }
        }
        for (const QString& band : passiveAmpBandKeys()) {
            if (!covered.contains(band)) {
                c.uncoveredBands.append(band);
            }
        }
        const QJsonObject bands = p.value(QStringLiteral("bandGainDb")).toObject();
        for (auto it = bands.begin(); it != bands.end(); ++it) {
            c.bandGain.insert(it.key(), {it.value().toDouble(0.0), source, QDate()});
        }
        const QJsonObject nominals = p.value(QStringLiteral("bandNominalWatts")).toObject();
        for (auto it = nominals.begin(); it != nominals.end(); ++it) {
            c.bandNominalWatts.insert(it.key(), it.value().toDouble(0.0));
        }
        if (const QString why = preset.consistencyError(); !why.isEmpty()) {
            return fail(why);
        }
        if (ids.contains(preset.id)) {
            return fail(QStringLiteral("duplicate preset id %1").arg(preset.id));
        }
        ids.insert(preset.id);
        presets.append(preset);
    }
    if (error) {
        error->clear();
    }
    return presets;
}

PassiveAmpConfig applyPassiveAmpPreset(const PassiveAmpConfig& base, const PassiveAmpPreset& preset)
{
    PassiveAmpConfig c = preset.config;
    c.name = base.name.isEmpty() ? preset.displayName : base.name;
    c.inLine = base.inLine;
    c.radio = base.radio;
    c.presetId = preset.id;
    return c;
}

PassiveAmpModel::PassiveAmpModel(QObject* parent)
    : QObject(parent)
{
    m_clock.start();
    m_peakExpiry.setSingleShot(true);
    m_peakExpiry.setInterval(static_cast<int>(kDrivePeakHoldMs) + 1);
    connect(&m_peakExpiry, &QTimer::timeout, this, &PassiveAmpModel::estimateChanged);
}

qint64 PassiveAmpModel::nowMs() const
{
    return m_nowMs ? m_nowMs() : m_clock.elapsed();
}

void PassiveAmpModel::setClock(std::function<qint64()> nowMs)
{
    m_nowMs = std::move(nowMs);
}

void PassiveAmpModel::setPresent(bool present)
{
    if (present == m_present) {
        return;
    }
    m_present = present;
    bindIfUnbound();
    emit stateChanged();
    emit estimateChanged();
}

void PassiveAmpModel::setConnectedRadio(const PassiveAmpRadio& radio)
{
    if (radio == m_connectedRadio) {
        return;
    }
    m_connectedRadio = radio;
    emit stateChanged();
    emit estimateChanged();
}

bool PassiveAmpModel::otherRadioConnected() const
{
    return !m_connectedRadio.isEmpty() && !m_config.radio.isEmpty()
        && !m_config.radio.sameRadio(m_connectedRadio);
}

bool PassiveAmpModel::boundRadioConnected() const
{
    return m_config.radio.sameRadio(m_connectedRadio);
}

bool PassiveAmpModel::bindToConnectedRadio()
{
    if (m_connectedRadio.isEmpty()) {
        return false;
    }
    PassiveAmpConfig c = m_config;
    c.radio = m_connectedRadio;
    setConfig(c);
    return true;
}

void PassiveAmpModel::bindIfUnbound()
{
    if (m_present && m_config.radio.isEmpty() && !m_connectedRadio.isEmpty()) {
        bindToConnectedRadio();
    }
}

void PassiveAmpModel::setConfig(const PassiveAmpConfig& config)
{
    if (config == m_config) {
        return;
    }
    const bool wasEstimating = estimating();
    const bool inLineChanged = config.inLine != m_config.inLine;
    m_config = config;
    PeripheralSettings::setDeviceObject(QLatin1String(kSettingsGroup), m_config.toJson());
    emit configChanged();
    if (inLineChanged) {
        emit stateChanged();
    } else {
        emitStateIfChanged(wasEstimating);
    }
    emit estimateChanged();
}

void PassiveAmpModel::setInLine(bool inLine)
{
    PassiveAmpConfig c = m_config;
    c.inLine = inLine;
    setConfig(c);
}

void PassiveAmpModel::setTxFrequencyMhz(double mhz)
{
    const QString band = passiveAmpBandForMhz(mhz);
    if (band == m_band) {
        return;
    }
    m_band = band;
    emit stateChanged();
    emit estimateChanged();
}

void PassiveAmpModel::setTxOutputMetering(bool metered, const QString& output)
{
    const QString name = metered ? QString() : output;
    if (metered == m_txOutputMetered && name == m_unmeteredOutput) {
        return;
    }
    const bool wasEstimating = estimating();
    m_txOutputMetered = metered;
    m_unmeteredOutput = name;
    emitStateIfChanged(wasEstimating);
    emit estimateChanged();
}

void PassiveAmpModel::setRadioForward(double watts, double swr, bool swrValid)
{
    const double w = std::isfinite(watts) ? std::max(0.0, watts) : 0.0;
    if (w == m_radioWatts && swr == m_radioSwr && swrValid == m_radioSwrValid) {
        return;
    }
    m_radioWatts = w;
    m_radioSwr = swr;
    m_radioSwrValid = swrValid;
    emit estimateChanged();
}

double PassiveAmpModel::heldDrivePeakWatts() const
{
    if (m_peakAtMs < 0 || nowMs() - m_peakAtMs > kDrivePeakHoldMs) {
        return 0.0;
    }
    return m_peakWatts;
}

void PassiveAmpModel::setRadioForwardInstant(double watts)
{
    const double w = std::isfinite(watts) ? std::max(0.0, watts) : 0.0;
    m_lastDriveWatts = w;
    const double held = heldDrivePeakWatts();
    if (w < held) {
        return;
    }
    const PassiveAmpEstimate before = estimate();
    m_peakWatts = w;
    m_peakAtMs = nowMs();
    m_peakExpiry.start();
    const PassiveAmpEstimate after = estimate();
    if (after.inputAboveMaximum != before.inputAboveMaximum
        || after.saturated != before.saturated) {
        emit estimateChanged();
    }
}

void PassiveAmpModel::setMeasuredOutput(double watts, bool calibrated)
{
    if (!std::isfinite(watts) || watts < 0.0) {
        return;
    }
    m_measuredWatts = watts;
    m_measuredCalibrated = calibrated;
    m_measuredStamp.start();
    if (calibrated) {
        learnGain(watts);
    }
    emit estimateChanged();
}

void PassiveAmpModel::learnGain(double outputWatts)
{
    const double drive = m_lastDriveWatts;
    const double held = heldDrivePeakWatts();
    if (!m_present || !m_config.inLine || !boundRadioConnected()
        || !m_config.invalidReason().isEmpty() || !m_config.coversBand(m_band)
        || drive < kMinLearnDriveWatts || drive < kSteadyDriveRatio * held
        || !(outputWatts > 0.0)) {
        return;
    }
    const PassiveAmpGain current = m_config.gainForBand(m_band);
    if (current.source == PassiveAmpGainSource::User) {
        return;
    }
    const PassiveAmpEstimate predicted =
        estimatePassiveAmpOutput(m_config, m_band, drive, std::nullopt, held);
    if (predicted.saturated || predicted.inputAboveMaximum
        || outputWatts >= m_config.maxOutputWatts) {
        return;
    }
    const std::optional<double> learned =
        m_learner.observe(m_band, current.db, 10.0 * std::log10(outputWatts / drive));
    if (!learned || (current.source == PassiveAmpGainSource::Measured
                     && std::fabs(*learned - current.db) < 0.05)) {
        return;
    }
    PassiveAmpConfig c = m_config;
    c.bandGain.insert(m_band, {*learned, PassiveAmpGainSource::Measured, QDate::currentDate()});
    setConfig(c);
}

void PassiveAmpModel::setFeedbackMeasure(const FeedbackMeasure& state)
{
    if (state == m_feedbackMeasure) {
        return;
    }
    m_feedbackMeasure = state;
    emit feedbackMeasureChanged();
}

QVariantMap PassiveAmpModel::feedbackMeasureRequest() const
{
    const bool on = m_present && m_config.measureFromFeedback && m_config.inLine
        && !m_connectedRadio.isEmpty() && boundRadioConnected();
    QVariantMap m{
        {QStringLiteral("on"), on},
        {QStringLiteral("portLossDb"), m_config.feedbackPortLossDb.value_or(0.0)},
        {QStringLiteral("couplingDb"),
         m_config.samplerCouplingDb.value_or(PassiveAmpConfig::kDefaultSamplerCouplingDb)},
    };
    if (m_config.feedbackAttenuationDb) {
        m.insert(QStringLiteral("att"), *m_config.feedbackAttenuationDb);
    }
    return m;
}

void PassiveAmpModel::clearMeasuredOutput()
{
    if (!m_measuredWatts) {
        return;
    }
    m_measuredWatts.reset();
    m_measuredStamp.invalidate();
    emit estimateChanged();
}

std::optional<double> PassiveAmpModel::freshMeasurement() const
{
    if (m_measuredWatts && m_measuredStamp.isValid()
        && m_measuredStamp.elapsed() <= kMeasuredFreshMs) {
        return m_measuredWatts;
    }
    return std::nullopt;
}

PassiveAmpEstimate PassiveAmpModel::estimate() const
{
    if (m_config.radio.isEmpty()) {
        PassiveAmpEstimate e;
        e.unavailableReason = passiveAmpNotTiedReason();
        return e;
    }
    if (!boundRadioConnected()) {
        const QString name = m_config.radio.name.isEmpty() ? m_config.radio.radioId
                                                           : m_config.radio.name;
        PassiveAmpEstimate e;
        e.unavailableReason = otherRadioConnected()
            ? QStringLiteral("Set up for %1, not the connected radio").arg(name)
            : QStringLiteral("Set up for %1, which is not connected").arg(name);
        return e;
    }
    PassiveAmpEstimate e = estimatePassiveAmpOutput(m_config, m_band, m_radioWatts,
                                                    freshMeasurement(), heldDrivePeakWatts());
    if (e.available && !m_txOutputMetered) {
        // The radio's forward power on this output is not a measurement, so
        // nothing derived from it holds: no estimate, and no drive flag. A
        // feedback measurement comes from the sampler, not from that power,
        // and stands.
        if (e.measured) {
            e.inputAboveMaximum = false;
        } else {
            e = PassiveAmpEstimate{};
            e.unavailableReason = passiveAmpUnmeteredReason(m_unmeteredOutput);
        }
    }
    e.measuredCalibrated = e.measured && m_measuredCalibrated;
    return e;
}

double PassiveAmpModel::outputWattsForDrive(double radioForwardWatts) const
{
    if (!boundRadioConnected() || !m_txOutputMetered) {
        return 0.0;
    }
    const PassiveAmpEstimate e = estimatePassiveAmpOutput(m_config, m_band, radioForwardWatts,
                                                          freshMeasurement());
    return e.available ? e.watts : 0.0;
}

bool PassiveAmpModel::estimating() const
{
    return m_present && estimate().available;
}

void PassiveAmpModel::emitStateIfChanged(bool wasEstimating)
{
    if (estimating() != wasEstimating) {
        emit stateChanged();
    }
}

void PassiveAmpModel::loadFromSettings()
{
    const QJsonObject obj = PeripheralSettings::deviceObject(QLatin1String(kSettingsGroup));
    const PassiveAmpConfig c = obj.isEmpty() ? PassiveAmpConfig{} : PassiveAmpConfig::fromJson(obj);
    const bool wasEstimating = estimating();
    const bool changed = c != m_config;
    m_config = c;
    const std::optional<QStringList> ids = PeripheralSettings::visibleDeviceIds();
    const bool present = ids && ids->contains(QLatin1String(kPeripheralId));
    const bool presentChanged = present != m_present;
    m_present = present;
    if (changed) {
        emit configChanged();
    }
    // Settings that name no radio stay unbound: they are not tied to whichever
    // radio happens to be connected without the user choosing it.
    if (presentChanged) {
        emit stateChanged();
    } else {
        emitStateIfChanged(wasEstimating);
    }
    emit estimateChanged();
}

void PassiveAmpModel::clearSettings()
{
    PeripheralSettings::removeDevice(QLatin1String(kSettingsGroup));
    const bool wasEstimating = estimating();
    if (m_config != PassiveAmpConfig{}) {
        m_config = PassiveAmpConfig{};
        emit configChanged();
    }
    emitStateIfChanged(wasEstimating);
    emit estimateChanged();
}

} // namespace AetherSDR
