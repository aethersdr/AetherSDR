#include "core/backends/icom/IcomSettings.h"

#include "core/AppSettings.h"
#include "core/backends/icom/IcomProtocol.h"

#include <QHostAddress>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringList>
#include <QUrl>
#include <QtGlobal>
#include <QJsonObject>

namespace AetherSDR {
namespace {

const QString kRootKey = QStringLiteral("Icom");

constexpr const char* kFieldUsername    = "username";
constexpr const char* kFieldLastHost    = "lastHost";
constexpr const char* kFieldControlPort = "controlPort";
constexpr const char* kFieldSerialPort  = "serialPort";
constexpr const char* kFieldAudioPort   = "audioPort";
constexpr const char* kFieldCivAddress  = "civAddress";
constexpr const char* kFieldCivSelection = "civSelection";
constexpr const char* kSelAuto   = "auto";
constexpr const char* kSelModel  = "model";
constexpr const char* kSelCustom = "custom";

quint16 portOr(const QJsonObject& obj, const char* field, quint16 fallback)
{
    const int v = obj.value(QLatin1String(field)).toInt(0);
    if (v <= 0 || v > 65535)
        return fallback;
    return static_cast<quint16>(v);
}

QString marketKey(const QString& host, quint16 port)
{
    const QString normalized = IcomSettings::normalizeHost(host);
    if (normalized.isEmpty()) { return {}; }
    return QStringLiteral("%1|%2").arg(normalized).arg(port);
}

}

QJsonObject IcomSettings::readObj()
{
    const QString json = AppSettings::instance().value(kRootKey, QString{}).toString();
    if (json.isEmpty())
        return {};
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

QString IcomSettings::ic7110Market(const QString& host, quint16 port)
{
    const QString key = marketKey(host, port);
    if (key.isEmpty()) { return {}; }
    return readObj().value("ic7110Markets").toObject().value(key).toString();
}

void IcomSettings::setIc7110Market(const QString& host, quint16 port, const QString& market)
{
    const QString key = marketKey(host, port);
    if (key.isEmpty()) { return; }
    QJsonObject obj = readObj();
    QJsonObject markets = obj.value("ic7110Markets").toObject();
    if (markets.value(key).toString() == market)
        return;
    if (market == "US" || market == "EU")
        markets.insert(key, market);
    else
        markets.remove(key);
    obj.insert("ic7110Markets", markets);
    writeObj(obj);
}

void IcomSettings::writeObj(const QJsonObject& obj)
{
    auto& s = AppSettings::instance();
    s.setValue(kRootKey,
               QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    s.save();
}

bool IcomSettings::wakeOnConnect()
{
    return readObj().value(QStringLiteral("wakeOnConnect")).toBool(false);
}

void IcomSettings::setWakeOnConnect(bool enabled)
{
    QJsonObject object = readObj();
    object.insert(QStringLiteral("wakeOnConnect"), enabled);
    writeObj(object);
}

bool IcomSettings::standbyOnDisconnect()
{
    return readObj().value(QStringLiteral("standbyOnDisconnect")).toBool(false);
}

void IcomSettings::setStandbyOnDisconnect(bool enabled)
{
    QJsonObject object = readObj();
    object.insert(QStringLiteral("standbyOnDisconnect"), enabled);
    writeObj(object);
}

QString IcomSettings::username()
{
    const QString stored = readObj().value(QLatin1String(kFieldUsername)).toString();
    if (!stored.isEmpty())
        return stored;
    return qEnvironmentVariable("AETHER_ICOM_USERNAME");
}

void IcomSettings::setUsername(const QString& username)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldUsername)] = username;
    writeObj(obj);
}

QString IcomSettings::normalizeHost(const QString& host)
{
    QString cleaned = host.trimmed();
    if (cleaned.startsWith(QLatin1Char('[')) && cleaned.endsWith(QLatin1Char(']'))
        && cleaned.size() >= 2) {
        cleaned = cleaned.mid(1, cleaned.size() - 2).trimmed();
    }
    if (cleaned.isEmpty()) {
        return {};
    }
    bool international = false;
    for (const QChar ch : cleaned) {
        international |= ch.unicode() > 0x7F;
        if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7F) {
            return {};
        }
    }
    const QHostAddress addr(cleaned);
    if (!addr.isNull()) {
        return addr.toString();
    }
    if (cleaned.size() > 1 && cleaned.endsWith(QLatin1Char('.'))) {
        cleaned.chop(1);
    }
    if (international) {
        cleaned = QString::fromLatin1(QUrl::toAce(cleaned));
    }
    if (cleaned.isEmpty() || cleaned.size() > 253) { return {}; }
    static const QRegularExpression kLabel(
        QStringLiteral("^[A-Za-z0-9](?:[A-Za-z0-9_-]{0,61}[A-Za-z0-9])?$"));
    const QStringList labels = cleaned.split(QLatin1Char('.'));
    for (const QString& label : labels) {
        if (!kLabel.match(label).hasMatch()) { return {}; }
    }
    return cleaned.toLower();
}

QString IcomSettings::lastHost()
{
    return normalizeHost(readObj().value(QLatin1String(kFieldLastHost)).toString());
}

void IcomSettings::setLastHost(const QString& host)
{
    QJsonObject obj = readObj();
    const QString normalized = normalizeHost(host);
    if (normalized.isEmpty()) {
        obj.remove(QLatin1String(kFieldLastHost));
    } else {
        obj[QLatin1String(kFieldLastHost)] = normalized;
    }
    writeObj(obj);
}

quint16 IcomSettings::controlPort()
{
    return portOr(readObj(), kFieldControlPort, icom::kControlPort);
}

quint16 IcomSettings::serialPort()
{
    return portOr(readObj(), kFieldSerialPort, icom::kSerialPort);
}

quint16 IcomSettings::audioPort()
{
    return portOr(readObj(), kFieldAudioPort, icom::kAudioPort);
}

void IcomSettings::setPorts(quint16 control, quint16 serial, quint16 audio)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldControlPort)] = control ? int(control) : int(icom::kControlPort);
    obj[QLatin1String(kFieldSerialPort)]  = serial ? int(serial) : int(icom::kSerialPort);
    obj[QLatin1String(kFieldAudioPort)]   = audio ? int(audio) : int(icom::kAudioPort);
    writeObj(obj);
}

quint16 IcomSettings::defaultBasePort()
{
    return icom::kControlPort;
}

quint16 IcomSettings::maximumBasePort()
{
    return 65533;
}

bool IcomSettings::usesDefaultPorts()
{
    return controlPort() == icom::kControlPort
        && serialPort() == icom::kSerialPort
        && audioPort() == icom::kAudioPort;
}

void IcomSettings::setBasePort(quint16 basePort)
{
    if (basePort == 0 || basePort > maximumBasePort()) {
        setPorts(icom::kControlPort, icom::kSerialPort, icom::kAudioPort);
        return;
    }

    setPorts(basePort,
             static_cast<quint16>(basePort + 1),
             static_cast<quint16>(basePort + 2));
}

std::uint8_t IcomSettings::civAddress()
{
    const int v = readObj().value(QLatin1String(kFieldCivAddress)).toInt(IcomSettings::kDefaultCivAddress);
    if (v <= 0 || v > 0xFF)
        return IcomSettings::kDefaultCivAddress;
    return static_cast<std::uint8_t>(v);
}

IcomSettings::CivSelection IcomSettings::civSelection()
{
    const QJsonObject obj = readObj();
    const QString sel = obj.value(QLatin1String(kFieldCivSelection)).toString();
    if (sel == QLatin1String(kSelAuto))
        return CivSelection::Auto;
    if (sel == QLatin1String(kSelModel))
        return CivSelection::Model;
    if (sel == QLatin1String(kSelCustom))
        return CivSelection::Custom;

    if (!obj.contains(QLatin1String(kFieldCivAddress)))
        return CivSelection::Auto;
    return civAddress() == kDefaultCivAddress ? CivSelection::Auto : CivSelection::Custom;
}

void IcomSettings::setCivAddressAuto()
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldCivSelection)] = QLatin1String(kSelAuto);
    writeObj(obj);
}

void IcomSettings::setCivAddressFromModel(std::uint8_t address)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldCivAddress)] = int(address);
    obj[QLatin1String(kFieldCivSelection)] = QLatin1String(kSelModel);
    writeObj(obj);
}

void IcomSettings::setCivAddress(std::uint8_t address)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldCivAddress)] = int(address);
    obj[QLatin1String(kFieldCivSelection)] = QLatin1String(kSelCustom);
    writeObj(obj);
}

void IcomSettings::reset()
{
    writeObj({});
}

}
