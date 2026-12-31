// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// FT8/FT4 tool: plays an alert's tone (Ft8AlertTones) on the
// system's default audio output, as WSJT-X plays its alerts on the "default audio device".
// Not for the radio's own sound path: the tones go to the speakers, never into a TX chain.

#include <QObject>
#include <QString>

class QAudioSink;
class QBuffer;

namespace AetherSDR {

class Ft8AlertPlayer : public QObject {
    Q_OBJECT
public:
    explicit Ft8AlertPlayer(QObject* parent = nullptr);
    ~Ft8AlertPlayer() override;

    // A category key, or "test". A tone still playing is cut off. False when the key is
    // unknown, the radio transmits or there is no usable output (the reason is in `error`).
    bool play(const QString& key, QString* error = nullptr);
    void stop();
    // While the radio transmits nothing plays, and a tone that is playing is cut off: if the default
    // output were routed to the radio (the hazard WSJT-X's Alerts page warns about), it would go on the air.
    void setTransmitting(bool on);

private:
    bool m_transmitting{false};
    QAudioSink* m_sink{nullptr};
    QBuffer* m_buffer{nullptr};
    QByteArray m_data;
};

} // namespace AetherSDR
