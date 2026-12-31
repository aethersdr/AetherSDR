// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: the control words at the start of the shared memory, through which jt9 is given a decode and says
// that it is done. WSJT-X has two forms of them, in front of the same audio and settings (Ft8Jt9DecData.h):
//
//   3.0.x  int ipc[3] = {stage, start, done}, read and written under the QSharedMemory lock. start 1 asks for a
//          decode; jt9 clears it, decodes, prints "<DecodeFinished>" and waits for done 1 (lib/jt9a.f90).
//   3.2    int {generation, state, version 2, progress}, read and written as atomics, without the lock
//          (DecoderIpcProtocol.h, lib/decoder_ipc_control.cpp). state: we make it 1 (ready), jt9 2 (decoding) and
//          3 (complete), we 0 (idle). Each decode has a generation, which "<DecodeFinished> ... gen=N" repeats.
//
// In both, 999 in the second word tells jt9 to quit.

#include "Ft8Jt9DecData.h"

#include <QAtomicInt>
#include <QByteArray>
#include <QString>

#include <cstddef>
#include <cstring>
#include <limits>

namespace AetherSDR {

class Ft8Jt9Ipc {
public:
    enum class Form { Wsjtx30, Wsjtx32 };
    static constexpr int kQuit = 999;

    explicit Ft8Jt9Ipc(Form form = Form::Wsjtx30) : m_form(form) {}

    Form form() const { return m_form; }
    bool needsLock() const { return m_form == Form::Wsjtx30; }
    qsizetype headerBytes() const { return qsizetype(sizeof(int)) * (m_form == Form::Wsjtx30 ? 3 : 4); }
    qsizetype totalBytes() const { return headerBytes() + qsizetype(sizeof(dec_data_t)); }
    dec_data_t* payload(void* memory) const
    {
        return reinterpret_cast<dec_data_t*>(static_cast<char*>(memory) + headerBytes());
    }

    // New memory: everything zero and jt9 idle.
    void initialize(void* memory)
    {
        std::memset(memory, 0, size_t(totalBytes()));
        m_generation = 0;
        if (m_form == Form::Wsjtx32) word(memory, 2).storeRelease(kVersion32);
    }
    // Asks for a decode of what the payload holds. False if jt9 is not idle.
    bool requestDecode(void* memory, int stage)
    {
        if (m_form == Form::Wsjtx30) {
            word(memory, 0).storeRelease(stage);
            word(memory, 1).storeRelease(1);
            return true;
        }
        if (word(memory, 1).loadAcquire() != Idle) return false;
        m_generation = m_generation == std::numeric_limits<int>::max() ? 1 : m_generation + 1;
        word(memory, 3).storeRelease(0);
        word(memory, 0).storeRelease(m_generation);
        return word(memory, 1).testAndSetOrdered(Idle, Ready);
    }
    // We saw the decode finish: jt9 may be asked again. False if it was not waiting for that.
    bool acknowledge(void* memory, int stage)
    {
        if (m_form == Form::Wsjtx30) {
            word(memory, 0).storeRelease(stage);
            word(memory, 2).storeRelease(1);
            return true;
        }
        return word(memory, 1).testAndSetOrdered(Complete, Idle);
    }
    // jt9 quits: within 10 ms when idle, else after the decode in progress. Either form: also for memory left by an
    // earlier run, whose form is not known.
    static void quit(void* memory) { word(memory, 1).storeRelease(kQuit); }

    // jt9's own lines about a decode, not decodes. 3.2's name the generation: another one's end is not ours.
    static bool isStatusLine(const QString& line)
    {
        return line.startsWith(QLatin1String("<DecodeStarted>")) || line.startsWith(QLatin1String("<DecodeFinished>"));
    }
    bool isFinished(const QString& line) const
    {
        if (!line.startsWith(QLatin1String("<DecodeFinished>"))) return false;
        return m_form == Form::Wsjtx30 || line.endsWith(QStringLiteral(" gen=%1").arg(m_generation));
    }

private:
    enum State { Idle = 0, Ready = 1, Decoding = 2, Complete = 3 };
    static constexpr int kVersion32 = 2;   // DECODER_IPC_VERSION; jt9 quits on any other

    static QBasicAtomicInt& word(void* memory, int index)
    {
        static_assert(sizeof(QBasicAtomicInt) == sizeof(int) && alignof(QBasicAtomicInt) == alignof(int));
        return reinterpret_cast<QBasicAtomicInt*>(memory)[index];
    }

    Form m_form;
    int  m_generation = 0;
};

} // namespace AetherSDR
