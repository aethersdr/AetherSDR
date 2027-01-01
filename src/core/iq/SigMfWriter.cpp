#include "core/iq/SigMfWriter.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QtEndian>

#include <cmath>

namespace AetherSDR {

namespace {
constexpr int kFullScale = 32768;   // DAX IQ is float, scaled as int16
} // namespace

bool SigMfWriter::fail(const QString& error)
{
    m_error = error;
    return false;
}

bool SigMfWriter::open(const QString& basePath, const Source& source)
{
    close();
    m_error.clear();
    if (source.sampleRate <= 0 || source.centerHz <= 0.0) {
        return fail(QStringLiteral("The pan's center frequency or IQ rate is not known."));
    }
    const QString dataPath = basePath + QStringLiteral(".sigmf-data");
    const QString metaPath = basePath + QStringLiteral(".sigmf-meta");
    if (QFile::exists(dataPath) || QFile::exists(metaPath)) {
        return fail(QStringLiteral("A recording with this name already exists."));
    }
    // Unbuffered: a write that fails is known at once, and the metadata never
    // names a sample that is not in the file.
    m_data.setFileName(dataPath);
    if (!m_data.open(QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Unbuffered)) {
        return fail(QStringLiteral("The recording could not be created: %1").arg(m_data.errorString()));
    }
    // Claimed here, because saveMetadata() replaces whatever has this name.
    QFile meta(metaPath);
    if (!meta.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        const QString error = meta.errorString();
        m_data.close();
        m_data.remove();
        return fail(QStringLiteral("The recording could not be created: %1").arg(error));
    }
    meta.close();
    m_metaPath = metaPath;
    m_source = source;
    m_source.startUtc = source.startUtc.toUTC();
    m_captures = {Capture{0, 0, std::llround(source.centerHz), false}};
    m_transmissions.clear();
    m_samples = 0;
    m_lost = 0;
    m_gaps = 0;
    m_gapsExact = true;
    m_levelMilliwatts = 0.0;
    m_levelReadings = 0;
    m_levelDropped = false;
    if (!saveMetadata()) {
        m_data.close();
        m_data.remove();
        QFile::remove(metaPath);
        return false;
    }
    return true;
}

bool SigMfWriter::write(const QVector<float>& iq)
{
    if (!isOpen()) { return false; }
    const qint64 samples = iq.size() / 2;
    m_bytes.resize(samples * kBytesPerSample);
    qToLittleEndian<float>(iq.constData(), samples * 2, m_bytes.data());
    if (m_data.write(m_bytes) != m_bytes.size()) {
        // A short write sets no error; a full disk is the usual cause.
        const QString error = m_data.error() == QFileDevice::NoError
            ? QStringLiteral("the disk did not take all of it.") : m_data.errorString();
        m_data.resize(m_samples * kBytesPerSample);     // no part of a packet
        return fail(QStringLiteral("The recording could not be written: %1").arg(error));
    }
    m_samples += samples;
    return true;
}

SigMfWriter::Capture& SigMfWriter::captureHere()
{
    m_metadataChanged = true;
    if (m_captures.last().start != m_samples) {
        m_captures.append(Capture{m_samples, m_lost, m_captures.last().centerHz, false});
    }
    return m_captures.last();
}

void SigMfWriter::setCenter(double hz)
{
    const qint64 centerHz = std::llround(hz);
    if (!isOpen() || centerHz <= 0 || centerHz == m_captures.last().centerHz) { return; }
    captureHere().centerHz = centerHz;
}

void SigMfWriter::addGap(qint64 samples, bool exact)
{
    if (!isOpen() || samples <= 0) { return; }
    ++m_gaps;
    m_lost += samples;
    m_gapsExact = m_gapsExact && exact;
    Capture& capture = captureHere();
    capture.lostBefore = m_lost;
    capture.gapMinimum = capture.gapMinimum || !exact;
}

void SigMfWriter::setTransmitting(bool keyed)
{
    if (!isOpen() || keyed == transmitting()) { return; }
    m_metadataChanged = true;
    if (keyed) {
        m_transmissions.append(Transmission{m_samples, -1});
    } else if (m_transmissions.last().start == m_samples) {
        m_transmissions.removeLast();       // shorter than one packet
    } else {
        m_transmissions.last().end = m_samples;
    }
}

void SigMfWriter::addLevelReading(double dbm, double lowHz, double highHz)
{
    if (!isOpen() || transmitting() || m_levelDropped || !std::isfinite(dbm)) { return; }
    const qint64 low = std::llround(lowHz);
    const qint64 high = std::llround(highHz);
    const qint64 centerHz = m_captures.last().centerHz;
    const qint64 halfHz = m_source.sampleRate / 2;
    if (high <= low || low < centerHz - halfHz || high > centerHz + halfHz) { return; }
    if (m_levelReadings > 0 && (low != m_levelLowHz || high != m_levelHighHz)) {
        dropLevelReference();
        return;
    }
    m_levelLowHz = low;
    m_levelHighHz = high;
    m_levelMilliwatts += std::pow(10.0, dbm / 10.0);
    ++m_levelReadings;
}

void SigMfWriter::dropLevelReference()
{
    if (!isOpen()) { return; }
    m_levelDropped = true;
    m_metadataChanged = true;
}

QByteArray SigMfWriter::metadata() const
{
    QJsonObject global{
        {QStringLiteral("core:datatype"), QStringLiteral("cf32_le")},
        {QStringLiteral("core:sample_rate"), m_source.sampleRate},
        {QStringLiteral("core:version"), QStringLiteral("1.2.6")},
        {QStringLiteral("core:recorder"), QStringLiteral("AetherSDR " AETHERSDR_VERSION)},
        {QStringLiteral("core:extensions"), QJsonArray{QJsonObject{
            {QStringLiteral("name"), QStringLiteral("aethersdr")},
            {QStringLiteral("version"), QStringLiteral("1.0.0")},
            {QStringLiteral("optional"), true}}}},
        {QStringLiteral("aethersdr:full_scale"), kFullScale}};
    if (!m_source.hardware.isEmpty()) {
        global.insert(QStringLiteral("core:hw"), m_source.hardware);
    }
    if (m_levelReadings > 0 && !m_levelDropped) {
        const double dbm = 10.0 * std::log10(m_levelMilliwatts / static_cast<double>(m_levelReadings));
        global.insert(QStringLiteral("aethersdr:level_ref_dbm"), std::round(dbm * 10.0) / 10.0);
        global.insert(QStringLiteral("aethersdr:level_ref_band_hz"), QJsonArray{m_levelLowHz, m_levelHighHz});
        global.insert(QStringLiteral("aethersdr:level_ref_readings"), m_levelReadings);
    }
    QJsonArray captures;
    for (const Capture& capture : m_captures) {
        const qint64 index = capture.start + capture.lostBefore;
        QJsonObject object{
            {QStringLiteral("core:sample_start"), capture.start},
            {QStringLiteral("core:global_index"), index},
            {QStringLiteral("core:frequency"), capture.centerHz},
            {QStringLiteral("core:datetime"), m_source.startUtc
                .addMSecs(index * 1000 / m_source.sampleRate).toString(Qt::ISODateWithMs)}};
        if (capture.gapMinimum) {
            object.insert(QStringLiteral("aethersdr:gap_minimum"), true);
        }
        captures.append(object);
    }
    QJsonArray annotations;
    for (const Transmission& transmission : m_transmissions) {
        QJsonObject object{
            {QStringLiteral("core:sample_start"), transmission.start},
            {QStringLiteral("core:label"), QStringLiteral("TX")}};
        if (transmission.end >= 0) {
            object.insert(QStringLiteral("core:sample_count"), transmission.end - transmission.start);
        }
        annotations.append(object);
    }
    return QJsonDocument(QJsonObject{
        {QStringLiteral("global"), global},
        {QStringLiteral("captures"), captures},
        {QStringLiteral("annotations"), annotations}}).toJson();
}

bool SigMfWriter::saveMetadata()
{
    if (!isOpen()) { return false; }
    const QByteArray json = metadata();
    QSaveFile file(m_metaPath);
    if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit()) {
        return fail(QStringLiteral("The recording's metadata could not be written: %1").arg(file.errorString()));
    }
    m_metadataChanged = false;
    return true;
}

bool SigMfWriter::close()
{
    if (!isOpen()) { return true; }
    setTransmitting(false);
    if (m_captures.size() > 1 && m_captures.last().start == m_samples) {
        m_captures.removeLast();        // no sample came after it
    }
    const bool saved = saveMetadata();
    m_data.close();
    return saved;
}

} // namespace AetherSDR
