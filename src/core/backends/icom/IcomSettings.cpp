#include "core/backends/icom/IcomSettings.h"

#include "core/AppSettings.h"
#include "core/backends/icom/IcomProtocol.h"

#include <QHostAddress>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QtGlobal>
#include <QJsonObject>

namespace AetherSDR {
namespace {

// Single nested-JSON key holding this backend's config (Principle V).
// Shape: {"username":string, "lastHost":string, "controlPort":int,
//         "serialPort":int, "audioPort":int, "civAddress":int,
//         "civSelection":"auto"|"model"|"custom", "wakeOnConnect":bool,
//         "standbyOnDisconnect":bool}
//
// Deliberately NO password field. See the header.
const QString kRootKey = QStringLiteral("Icom");

constexpr const char* kFieldUsername    = "username";
constexpr const char* kFieldLastHost    = "lastHost";
constexpr const char* kFieldControlPort = "controlPort";
constexpr const char* kFieldSerialPort  = "serialPort";
constexpr const char* kFieldAudioPort   = "audioPort";
constexpr const char* kFieldCivAddress  = "civAddress";
// WHICH of the three ways the address was chosen — see IcomSettings::CivSelection.
// Absent means a pre-existing settings file, which civSelection() migrates.
constexpr const char* kFieldCivSelection = "civSelection";
constexpr const char* kSelAuto   = "auto";
constexpr const char* kSelModel  = "model";
constexpr const char* kSelCustom = "custom";

// Validate a port on the way OUT, not just on the way in. A hand-edited or
// truncated settings file must not be able to command a nonsense port
// (Principle VII); 0 in particular would bind an ephemeral local port and then
// tell the radio to reply to the wrong one.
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
    const QString keyHost = normalized.isEmpty() ? host.trimmed().toLower() : normalized;
    return QStringLiteral("%1|%2").arg(keyHost).arg(port);
}

}  // namespace

QJsonObject IcomSettings::readObj()
{
    const QString json = AppSettings::instance().value(kRootKey, QString{}).toString();
    if (json.isEmpty())
        return {};
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

QString IcomSettings::ic7110Market(const QString& host, quint16 port)
{
    return readObj().value("ic7110Markets").toObject().value(marketKey(host, port)).toString();
}

void IcomSettings::setIc7110Market(const QString& host, quint16 port, const QString& market)
{
    auto obj = readObj();
    auto markets = obj.value("ic7110Markets").toObject();
    const auto key = marketKey(host, port);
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
    // COMMIT. setValue() only inserts into the in-memory map and marks the row
    // dirty; save() is what runs the transaction, and there is no autosave
    // timer. Without this the host, user name and ports reach disk only when
    // some unrelated caller happens to save() later in the session — which is
    // why this looked like it worked. Hl2Settings::setSpanMhz, the sibling this
    // is modelled on, calls both.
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
    // Headless fallback, symmetric with IcomCredentials' password env var: an
    // automation launch on a fresh profile has nothing stored and no dialog to
    // type into, so `connect ip <host> icom` would fail on a missing user name
    // even with the password supplied.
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
    for (const QChar ch : cleaned) {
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
    static const QRegularExpression kHostNameRe(
        QStringLiteral("^[A-Za-z0-9]([A-Za-z0-9._-]*[A-Za-z0-9])?$"));
    if (cleaned.size() <= 253 && kHostNameRe.match(cleaned).hasMatch()) {
        return cleaned.toLower();
    }
    return {};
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
    // Written together because they are configured together on the radio and a
    // half-applied change is a connect failure that names the wrong cause.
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

    // Migration for files written before this field existed: the old free-text box
    // stored kDefaultCivAddress when left blank, so a stored 0xA4 almost always
    // means "untouched" and migrates to Auto (on a real IC-705 auto-detect still
    // resolves 0xA4). Any other value was typed, so it migrates to Custom.
    if (!obj.contains(QLatin1String(kFieldCivAddress)))
        return CivSelection::Auto;
    return civAddress() == kDefaultCivAddress ? CivSelection::Auto : CivSelection::Custom;
}

void IcomSettings::setCivAddressAuto()
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldCivSelection)] = QLatin1String(kSelAuto);
    // The address is left where it is ON PURPOSE. Switching to Auto and back to
    // Custom in one sitting should not silently discard the value that was
    // typed, and nothing reads it while the selection says Auto.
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

}  // namespace AetherSDR
