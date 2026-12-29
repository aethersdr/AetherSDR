#include "core/tnc/AgwpeFraming.h"

#include <QtEndian>

namespace AetherSDR::agwpe {

namespace {

void putCall(QByteArray& out, int offset, const QString& call)
{
    const QByteArray ascii = call.toLatin1().left(kCallBytes - 1); // keep a NUL
    for (int i = 0; i < ascii.size(); ++i)
        out[offset + i] = ascii.at(i);
}

QString getCall(const QByteArray& in, int offset)
{
    const QByteArray field = in.mid(offset, kCallBytes);
    const int nul = field.indexOf('\0');
    return QString::fromLatin1(nul < 0 ? field : field.left(nul)).trimmed();
}

} // namespace

QByteArray u32le(quint32 value)
{
    QByteArray out(4, '\0');
    qToLittleEndian<quint32>(value, out.data());
    return out;
}

QByteArray encode(const Frame& frame)
{
    QByteArray out(kHeaderBytes, '\0');
    out[0] = static_cast<char>(frame.port);
    out[4] = frame.kind;
    out[6] = static_cast<char>(frame.pid);
    putCall(out, 8, frame.from);
    putCall(out, 18, frame.to);
    qToLittleEndian<quint32>(static_cast<quint32>(frame.data.size()), out.data() + 28);
    out.append(frame.data);
    return out;
}

QVector<Frame> Decoder::feed(const QByteArray& bytes)
{
    QVector<Frame> frames;
    if (m_failed)
        return frames;
    m_buffer.append(bytes);
    while (m_buffer.size() >= kHeaderBytes) {
        const quint32 len = qFromLittleEndian<quint32>(m_buffer.constData() + 28);
        if (len > kMaxDataBytes) {
            m_failed = true;
            m_buffer.clear();
            return frames;
        }
        const int total = kHeaderBytes + static_cast<int>(len);
        if (m_buffer.size() < total)
            break;
        Frame f;
        f.port = static_cast<quint8>(m_buffer.at(0));
        f.kind = m_buffer.at(4);
        f.pid = static_cast<quint8>(m_buffer.at(6));
        f.from = getCall(m_buffer, 8);
        f.to = getCall(m_buffer, 18);
        f.data = m_buffer.mid(kHeaderBytes, static_cast<int>(len));
        frames.append(f);
        m_buffer.remove(0, total);
    }
    return frames;
}

void Decoder::reset()
{
    m_buffer.clear();
    m_failed = false;
}

} // namespace AetherSDR::agwpe
