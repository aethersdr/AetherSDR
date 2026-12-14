#include "core/backends/hl2/Hl2ControlRequest.h"

namespace AetherSDR::hl2 {

bool Hl2ControlRequest::arm(const Request& r) noexcept
{
    if (m_state != State::Idle)
        return false;
    if (!isRequestableAddress(r.addr))
        return false;
    m_request = r;
    m_reply = {};
    m_state = State::Queued;
    m_framesLeft = 0;
    return true;
}

std::optional<Cc> Hl2ControlRequest::wireBank() const noexcept
{
    if (m_state != State::Queued)
        return std::nullopt;
    return withRespRqst(ccRegister(m_request.addr, m_request.data), true);
}

void Hl2ControlRequest::onRequestSent(std::int64_t nowMs) noexcept
{
    if (m_state != State::Queued)
        return;
    m_state = State::Awaiting;
    m_framesLeft = m_deadlineFrames;
    m_floorAtMs = nowMs + m_floorMs;
}

void Hl2ControlRequest::onEp6Frame(std::int64_t nowMs) noexcept
{
    switch (m_state) {
    case State::Awaiting:
        if (m_framesLeft > 0)
            --m_framesLeft;
        if (m_framesLeft <= 0 && nowMs >= m_floorAtMs) {
            ++m_timeouts;
            m_floorAtMs = nowMs + m_floorMs;
            settle(Outcome::TimedOut, 0);
        }
        break;
    case State::Quarantine:
        if (m_framesLeft > 0)
            --m_framesLeft;
        if (m_framesLeft <= 0 && nowMs >= m_floorAtMs) {
            m_state = State::Idle;
            m_request = {};
        }
        break;
    case State::Idle:
    case State::Queued:
    case State::Settled:
        break;
    }
}

bool Hl2ControlRequest::matches(const Ep6Response& r) const noexcept
{
    if (!r.ack)
        return false;
    if (m_state != State::Awaiting)
        return false;
    if (r.raddr == kRespAddrError)
        return true;
    if (r.raddr != m_request.addr)
        return false;
    if (m_request.echo == Echo::Exact && r.data != m_request.data)
        return false;
    return true;
}

bool Hl2ControlRequest::onResponse(const Ep6Response& r) noexcept
{
    if (!r.ack)
        return false;

    if (!matches(r)) {
        ++m_staleAcks;
        return false;
    }

    if (r.raddr == kRespAddrError) {
        ++m_refusals;
        settle(Outcome::Refused, r.data);
    } else {
        ++m_answered;
        settle(Outcome::Answered, r.data);
    }
    return true;
}

std::optional<Hl2ControlRequest::Reply> Hl2ControlRequest::takeReply() noexcept
{
    if (m_state != State::Settled)
        return std::nullopt;
    const Reply out = m_reply;
    m_reply = {};
    if (out.outcome == Outcome::TimedOut && m_quarantineFrames > 0) {
        m_state = State::Quarantine;
        m_framesLeft = m_quarantineFrames;
    } else {
        m_state = State::Idle;
        m_request = {};
    }
    return out;
}

void Hl2ControlRequest::reset() noexcept
{
    m_state = State::Idle;
    m_request = {};
    m_reply = {};
    m_framesLeft = 0;
    m_floorAtMs = 0;
}

void Hl2ControlRequest::settle(Outcome outcome, std::uint32_t data) noexcept
{
    m_reply.outcome = outcome;
    m_reply.addr = m_request.addr;
    m_reply.data = data;
    m_state = State::Settled;
    m_framesLeft = 0;
}

}
