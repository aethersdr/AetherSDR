// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once

#include "Ft8Decoder.h"
#include "Ft8Jt9Ipc.h"
#include "Ft8StageSchedule.h"

#include <functional>
#include <memory>
#include <vector>

class QProcess;
class QSharedMemory;

namespace AetherSDR {

// WSJT-X's own jt9 (Ft8Jt9Version::supported), run as WSJT-X runs it: a child process that reads the
// audio and its orders from shared memory (Ft8Jt9DecData.h, Ft8Jt9Ipc.h) and prints its decodes.
class Ft8Jt9Decoder final : public Ft8Decoder {
    Q_OBJECT
public:
    explicit Ft8Jt9Decoder(QObject* parent = nullptr);
    ~Ft8Jt9Decoder() override;

    static QString defaultProgram();   // where a stock WSJT-X keeps its jt9

    bool start() override;
    void stop() override;
    bool isRunning() const override { return m_running; }
    bool isBusy() const override { return m_busy; }
    QString workingFolder() const override { return m_runDir; }
    void setSettings(const Ft8DecoderSettings& settings) override { m_settings = settings; }
    Ft8MultithreadSettings effectiveMultithread() const override;
    QVector<double> passSeconds(Ft8Mode mode) const override;
    void beginSlot(const Ft8DecoderSlot& slot) override;
    void feed(const qint16* samples, int count) override;
    void dropSlot() override { m_dropped = true; }
    void discard() override;

private:
    dec_data_t* dd();
    void withLock(const std::function<void()>& fn);   // under the memory's lock, where this jt9 uses it
    void startStage(int stage);
    void finishStage();
    void readLines();
    QString program() const;
    bool launch(const QString& jt9, const struct Ft8Jt9Version& version);
    quint64 m_probe = 0;
    bool m_multithreadAvailable = false;

    Ft8DecoderSettings m_settings;

    // This run's decoder: created at start, handed to the reaper at stop.
    std::unique_ptr<QSharedMemory> m_shm;
    Ft8Jt9Ipc m_ipc;                // how this jt9 is told what to do
    bool m_incompatible = false;    // this jt9 said that it does not know them
    std::unique_ptr<QProcess> m_proc;
    bool m_running = false;
    bool m_startDeferred = false;   // waiting for an earlier run to let go of its memory
    QString m_runDir;

    // The slot being filled.
    Ft8DecoderSlot m_slot;
    int m_nutc = 0;
    std::vector<qint16> m_audio;
    int m_filled = 0;
    bool m_dropped = true;
    std::vector<Ft8Stage> m_stages;
    size_t m_nextStage = 0;
    QString m_lastBand;
    bool m_bandChanged = false;     // for the multithreaded decoder's lbandchanged

    // The stage jt9 is working on.
    quint64 m_requestId = 0;
    bool m_busy = false;
    Ft8DecoderSlot m_busySlot;
    int m_busyStage = 0;
    int m_busyDecodes = 0;
    bool m_busyLast = false;
    // Stages whose audio was complete while jt9 was busy. They run late, in order: skipping the
    // 13.5 s stage would leave ft8_decode's dd1 holding the 11.8 s snapshot, which the 14.4 s
    // stage copies (11.8-13.5 s become silence). jt9 bounds a late 13.5 s stage itself (it
    // bails at 14.3 s by the clock).
    std::vector<int> m_pending;
};

} // namespace AetherSDR
