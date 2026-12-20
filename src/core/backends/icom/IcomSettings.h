#pragma once

#include <QString>

#include <cstdint>

class QJsonObject;

namespace AetherSDR {

class IcomSettings {
public:
    static QString username();
    static void setUsername(const QString& username);

    static bool wakeOnConnect();
    static void setWakeOnConnect(bool enabled);
    static bool standbyOnDisconnect();
    static void setStandbyOnDisconnect(bool enabled);

    // Normalize a user-entered IP literal or hostname, or return empty if invalid.
    static QString normalizeHost(const QString& host);

    static QString lastHost();
    static void setLastHost(const QString& host);

    static quint16 controlPort();
    static quint16 serialPort();
    static quint16 audioPort();
    static void setPorts(quint16 control, quint16 serial, quint16 audio);

    static quint16 defaultBasePort();
    static quint16 maximumBasePort();
    static bool usesDefaultPorts();
    static void setBasePort(quint16 basePort);

    static std::uint8_t civAddress();

    enum class CivSelection { Auto, Model, Custom };
    static CivSelection civSelection();

    static void setCivAddressAuto();
    static void setCivAddressFromModel(std::uint8_t address);
    static void setCivAddress(std::uint8_t address);

    static constexpr std::uint8_t kDefaultCivAddress = 0xA4;

    static QString ic7110Market(const QString& host, quint16 port);
    static void setIc7110Market(const QString& host, quint16 port, const QString& market);

    static void reset();

private:
    static QJsonObject readObj();
    static void writeObj(const QJsonObject& obj);
};

}
