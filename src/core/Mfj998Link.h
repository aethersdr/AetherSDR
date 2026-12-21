#pragma once

// Mfj998Link: the GUI's side of the MFJ-998. The serial engine
// (Mfj998Connection) runs on a worker thread - in AetherSDR the
// ExtControllers thread the other serial controllers use - so the 30-80 ms
// between the wake byte and the frame does not wait for spectrum painting
// or the radio connection on the main thread (2026-12-20: frames 90-209 ms
// late, most commands lost). Every call is queued to the engine; its
// signals come back queued. The link keeps the last snapshot, so isOpen(),
// description() and snapshot() answer at once on the main thread. Requests
// do not return a verdict: a refusal arrives as refused(reason).

#include "Mfj998Protocol.h"

#include <QJsonObject>
#include <QObject>
#include <QString>

class QThread;

namespace AetherSDR {

class Mfj998Connection;

class Mfj998Link : public QObject {
    Q_OBJECT
public:
    explicit Mfj998Link(QObject* parent = nullptr);
    ~Mfj998Link() override;

    // Moves the engine to the thread (call once, before open()).
    void moveEngineTo(QThread* thread);
    // Closes the port and deletes the engine on its own thread (blocking).
    // Call before that thread stops; the destructor does it otherwise.
    void shutdown();

    void open(const QString& portName);
    void close();
    bool isOpen() const { return m_open; }
    QString description() const;
    QString portName() const { return m_portName; }

    void setTuneAllowed(bool on);
    void setReadsEnabled(bool on);
    void setControlAllowed(bool on);
    void setTelemetryPreference(int value);
    void setTransmitting(bool on);

    void requestTune();
    void requestBypass();
    void requestRestore();
    void requestControl(Mfj998::Control c, int value);

    QJsonObject snapshot() const { return m_snapshot; }

signals:
    void connected();
    void disconnected();
    void statusChanged(const QJsonObject& snapshot);
    void connectionFailed(const QString& errorString);
    void refused(const QString& reason);

private:
    template <typename F>
    void call(F&& f);

    Mfj998Connection* m_engine = nullptr;
    QJsonObject m_snapshot;
    QString m_portName;
    bool m_open = false;
};

}  // namespace AetherSDR
