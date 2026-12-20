#include "core/backends/hl2/Hl2Receivers.h"

#include <algorithm>

namespace AetherSDR::hl2 {

namespace {
constexpr QLatin1String kPanPrefix("hl2-");
}

QString hl2PanId(int uiNumber)
{
    return kPanPrefix + QString::number(uiNumber);
}

std::optional<int> hl2PanNumber(const QString& panId)
{
    if (!panId.startsWith(kPanPrefix))
        return std::nullopt;
    bool ok = false;
    const int n = QStringView(panId).mid(kPanPrefix.size()).toInt(&ok);
    if (!ok || n < 0)
        return std::nullopt;
    return n;
}

int hl2RoleAfterRemove(int role, int removedDdc)
{
    if (role == removedDdc)
        return -1;
    return role > removedDdc ? role - 1 : role;
}

void Hl2ReceiverMap::truncate(int count)
{
    if (count < 0)
        count = 0;
    if (static_cast<std::size_t>(count) >= m_rx.size())
        return;
    m_rx.erase(m_rx.begin() + count, m_rx.end());
}

void Hl2ReceiverMap::reset(int count)
{
    m_rx.clear();
    if (count < 0)
        count = 0;
    m_rx.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        Hl2ReceiverIds ids;
        ids.ddcIndex = i;
        ids.uiNumber = i;
        ids.panId = hl2PanId(i);
        m_rx.push_back(std::move(ids));
    }
}

const Hl2ReceiverIds* Hl2ReceiverMap::byDdc(int ddcIndex) const
{
    for (const auto& r : m_rx)
        if (r.ddcIndex == ddcIndex)
            return &r;
    return nullptr;
}

const Hl2ReceiverIds* Hl2ReceiverMap::byUi(int uiNumber) const
{
    for (const auto& r : m_rx)
        if (r.uiNumber == uiNumber)
            return &r;
    return nullptr;
}

const Hl2ReceiverIds* Hl2ReceiverMap::byDspChannel(int dspChannel) const
{
    if (dspChannel < 0)
        return nullptr;
    for (const auto& r : m_rx)
        if (r.dspChannel == dspChannel)
            return &r;
    return nullptr;
}

const Hl2ReceiverIds* Hl2ReceiverMap::byPanId(const QString& panId) const
{
    const auto n = hl2PanNumber(panId);
    return n ? byUi(*n) : nullptr;
}

Hl2ReceiverIds* Hl2ReceiverMap::mutableByDdc(int ddcIndex)
{
    for (auto& r : m_rx)
        if (r.ddcIndex == ddcIndex)
            return &r;
    return nullptr;
}

int Hl2ReceiverMap::append()
{
    Hl2ReceiverIds ids;
    ids.ddcIndex = static_cast<int>(m_rx.size());

    int candidate = 0;
    while (std::any_of(m_rx.cbegin(), m_rx.cend(),
                       [candidate](const Hl2ReceiverIds& r) {
                           return r.uiNumber == candidate;
                       })) {
        ++candidate;
    }
    ids.uiNumber = candidate;
    ids.panId = hl2PanId(ids.uiNumber);
    m_rx.push_back(std::move(ids));
    return m_rx.back().ddcIndex;
}

bool Hl2ReceiverMap::remove(int ddcIndex)
{
    for (std::size_t i = 0; i < m_rx.size(); ++i) {
        if (m_rx[i].ddcIndex != ddcIndex)
            continue;
        m_rx.erase(m_rx.begin() + static_cast<std::ptrdiff_t>(i));
        for (std::size_t k = i; k < m_rx.size(); ++k)
            m_rx[k].ddcIndex = static_cast<int>(k);
        return true;
    }
    return false;
}

}
