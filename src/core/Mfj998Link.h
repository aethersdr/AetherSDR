#pragma once

// The GUI's side of the MFJ-998. Mfj998Connection runs on the ExtControllers
// thread, so the 30-80 ms between wake byte and frame does not wait for the main
// thread. Calls and signals are queued; isOpen(), description() and snapshot()
// answer from the last snapshot. A refusal arrives as refused(reason).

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
    void setTransmitting(bool on);
    void setRadioTune(bool on);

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
