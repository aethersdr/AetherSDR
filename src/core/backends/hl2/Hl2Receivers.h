#pragma once

#include <QString>

#include <optional>
#include <vector>

namespace AetherSDR::hl2 {

struct Hl2ReceiverIds {
    int ddcIndex = 0;
    int dspChannel = -1;
    int analyzerId = -1;
    int uiNumber = 0;
    QString panId;
};

QString hl2PanId(int uiNumber);

std::optional<int> hl2PanNumber(const QString& panId);

int hl2RoleAfterRemove(int role, int removedDdc);

class Hl2ReceiverMap {
public:
    void reset(int count);
    void truncate(int count);
    void clear() { m_rx.clear(); }

    [[nodiscard]] int size() const noexcept { return static_cast<int>(m_rx.size()); }
    [[nodiscard]] bool empty() const noexcept { return m_rx.empty(); }

    [[nodiscard]] const std::vector<Hl2ReceiverIds>& all() const noexcept { return m_rx; }

    [[nodiscard]] const Hl2ReceiverIds* byDdc(int ddcIndex) const;
    [[nodiscard]] const Hl2ReceiverIds* byUi(int uiNumber) const;
    [[nodiscard]] const Hl2ReceiverIds* byDspChannel(int dspChannel) const;
    [[nodiscard]] const Hl2ReceiverIds* byPanId(const QString& panId) const;

    [[nodiscard]] Hl2ReceiverIds* mutableByDdc(int ddcIndex);

    int append();

    bool remove(int ddcIndex);

private:
    std::vector<Hl2ReceiverIds> m_rx;
};

}
