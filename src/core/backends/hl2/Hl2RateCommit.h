#pragma once

#include <QtGlobal>

#include <atomic>

namespace AetherSDR::hl2 {

class RateCommitLedger {
public:
    explicit RateCommitLedger(int initialRateHz) : m_committed(initialRateHz) {}

    int committed() const { return m_committed.load(std::memory_order_acquire); }

    void commit(int rateHz) { m_committed.store(rateHz, std::memory_order_release); }

    quint64 beginCrossing()
    {
        return m_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    }

    bool isCurrent(quint64 generation) const
    {
        return generation == m_generation.load(std::memory_order_acquire);
    }

    quint64 generation() const { return m_generation.load(std::memory_order_acquire); }

private:
    std::atomic<int> m_committed;
    std::atomic<quint64> m_generation {0};
};

}
