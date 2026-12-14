#pragma once

#include <QObject>
#include <QString>

#include <functional>

namespace AetherSDR {

// A TCI client inside AetherSDR, with no socket: a CTR2 USB link carrying TCI
// (RFC #7720). The server treats it exactly like a WebSocket client: the same
// init burst, per-client state and TX arbitration. sendText() is handled as a
// text frame; text for the client arrives through textReceived(), in order.
// Binary frames (audio, IQ, line-out) have no route to it and are dropped.
//
// Destroying the object disconnects the client through the server's normal
// disconnect path, which releases any key it holds.
class TciLocalClient : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    // Starts delivery through textReceived(): first the text the server sent
    // since attaching (its init burst), then everything as it comes. Call it
    // once the signals are connected.
    virtual void start() = 0;
    // One or more whole commands, each ending in ';'. False, doing nothing,
    // once the session has ended.
    virtual bool sendText(const QString& text) = 0;

signals:
    void textReceived(const QString& text);
    void binaryDropped(qint64 bytes);
    // The server ended the session (TCI turned off, or the client closed).
    // Emitted at most once; the object may then be deleted.
    void closed(const QString& reason);
};

// Attaches a client labeled `label` (shown where a network client shows its
// address). Returns nullptr, with a reason for the operator in *whyNot, when
// no session can start, for example while the TCI server is off. The caller
// owns the returned object.
using TciLocalClientFactory =
    std::function<TciLocalClient*(const QString& label, QString* whyNot)>;

} // namespace AetherSDR
