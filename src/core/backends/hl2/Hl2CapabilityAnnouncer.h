#pragma once

namespace AetherSDR::hl2 {

class ReceiverCeilingAnnouncer {
public:
    void seed(int ceiling) noexcept { m_announced = ceiling; }

    void reset() noexcept { m_announced = kNone; }

    [[nodiscard]] bool shouldAnnounce(int ceiling) noexcept
    {
        if (ceiling == m_announced)
            return false;
        m_announced = ceiling;
        return true;
    }

    [[nodiscard]] int announced() const noexcept { return m_announced; }

    static constexpr int kNone = -1;

private:
    int m_announced = kNone;
};

}
