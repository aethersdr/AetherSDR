#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QString>
#include <QVector>

namespace AetherSDR {

// Writes one I/Q recording as a SigMF pair: <base>.sigmf-data holds the samples
// as the radio sent them (float32 little-endian I,Q), <base>.sigmf-meta says what
// they are. docs/iq-recording-format.md describes the fields. A sample is one I,Q
// pair. Used on one thread. Never overwrites a file.
class SigMfWriter {
public:
    static constexpr int kBytesPerSample = 8;

    struct Source {
        int sampleRate = 0;
        double centerHz = 0.0;
        QDateTime startUtc;     // of the first sample
        QString hardware;       // the radio's model; nothing that names a station
    };

    SigMfWriter() = default;
    ~SigMfWriter() { close(); }
    SigMfWriter(const SigMfWriter&) = delete;
    SigMfWriter& operator=(const SigMfWriter&) = delete;

    // Each returns false on a failure and errorString() says which.
    bool open(const QString& basePath, const Source& source);
    bool write(const QVector<float>& iq);
    bool saveMetadata();
    bool close();

    // Each takes effect at the next sample written.
    void setCenter(double hz);
    void setTransmitting(bool keyed);
    void addGap(qint64 samples, bool exact);

    // One S-meter reading of a receiver with this passband. The power average
    // over the recording lets a player give the samples their dBm back. Counted
    // only while receiving and while the recording holds the whole passband. A
    // passband that moves drops the reference: the average would mix two bands.
    void addLevelReading(double dbm, double lowHz, double highHz);
    // The samples no longer stand in one relation to dBm for this recording.
    void dropLevelReference();

    bool isOpen() const { return m_data.isOpen(); }
    bool metadataChanged() const { return m_metadataChanged; }
    QString dataPath() const { return m_data.fileName(); }
    QString errorString() const { return m_error; }
    // These keep the last recording's figures after its close.
    qint64 samples() const { return m_samples; }
    qint64 lostSamples() const { return m_lost; }
    int gaps() const { return m_gaps; }
    bool gapsExact() const { return m_gapsExact; }
    qsizetype captures() const { return m_captures.size(); }

private:
    struct Capture {
        qint64 start = 0;
        qint64 lostBefore = 0;      // since the start of the recording
        qint64 centerHz = 0;
        bool gapMinimum = false;
    };
    struct Transmission {
        qint64 start = 0;
        qint64 end = -1;            // -1: still transmitting
    };

    Capture& captureHere();
    bool transmitting() const { return !m_transmissions.isEmpty() && m_transmissions.last().end < 0; }
    QByteArray metadata() const;
    bool fail(const QString& error);

    QFile m_data;
    QString m_metaPath;
    QString m_error;
    Source m_source;
    QVector<Capture> m_captures;
    QVector<Transmission> m_transmissions;
    QByteArray m_bytes;
    qint64 m_samples = 0;
    qint64 m_lost = 0;
    int m_gaps = 0;
    bool m_gapsExact = true;
    bool m_metadataChanged = false;
    double m_levelMilliwatts = 0.0;     // the readings' sum
    qint64 m_levelReadings = 0;
    qint64 m_levelLowHz = 0;
    qint64 m_levelHighHz = 0;
    bool m_levelDropped = false;
};

} // namespace AetherSDR
