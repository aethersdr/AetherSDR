#pragma once

#include "AetherPDProtocol.h"

#include <QByteArray>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <optional>
#include <memory>
#include <utility>

class QNetworkReply;

namespace AetherSDR {

// The in-radio tailnet shim's container name (its image label). The Waveforms
// dialog offers "Configure…" only for a Docker waveform with this name.
inline constexpr const char* kTailnetShimContainerName = "flex-tailnet-shim";

// The same shim installed as a legacy waveform on a radio with no Waveform
// Processor (tools/flex-tailnet-shim/native/AetherTailnet.cfg: Name).
inline constexpr const char* kTailnetShimNativeName = "AetherTailnet";

// True for an installed waveform that is the shim, in either package.
inline bool isTailnetShimWaveform(const QString& name, bool isContainer)
{
    return isContainer ? name == QLatin1String(kTailnetShimContainerName)
                       : name == QLatin1String(kTailnetShimNativeName);
}

// TCP port of the shim's provisioning API on the radio's LAN address
// (tools/flex-tailnet-shim/api.go: ProvisionPort).
inline constexpr quint16 kTailnetShimApiPort = 48992;

// A 4O3A station accessory the container heard on the radio's LAN.
struct TailnetShimDevice {
    QString kind;   // "Antenna Genius", "Power Genius XL", "Tuner Genius XL"
    QString name;
    QString ip;
    int port{0};
};

// A tailnet device the shim may send the radio's announcement to.
struct TailnetShimAnnouncePeer {
    QString id;        // stable tailnet node ID
    QString name;
    QString os;
    bool online{false};
    bool announced{false};
    QString via;       // "helper": the device's discovery helper receives it
    QString skipped;   // why it isn't announced to, when it isn't
};

// What GET /v1/status returns. Never contains a secret.
struct TailnetShimStatus {
    QString version;
    bool provisioned{false};
    // unprovisioned | local | starting | needs_login | needs_approval | running | error
    QString state;
    QString hostname;
    QString installationId;
    int managedOwnerVersion{0};
    int ownerKeyVersion{0};
    QString tailnetIp;
    QString dnsName;
    QStringList allow;
    int sessions{0};
    QString lastError;
    QStringList routes;              // extra LAN devices the operator listed
    bool shareDiscovered{true};      // share discovered station devices
    QList<TailnetShimDevice> discovered;
    QStringList advertisedRoutes;    // what the tailnet is offered now
    QStringList approvedRoutes;      // what the admin console has approved
    QString keyExpiry;               // RFC 3339 when the sign-in expires; empty: never
    // No tailnet owns the radio yet (never provisioned, or a QR sign-in that
    // never completed): provisioning needs no admin token.
    bool claimable{false};
    // False when the shim predates the announcement feature (no "announcement").
    bool announceSupported{false};
    QString announce{QStringLiteral("all")};   // all | only | off
    QStringList announceTo;                    // node IDs kept whatever the mode
    QString announceHeard;                     // RFC 3339; empty: never heard
    QList<TailnetShimAnnouncePeer> announceDevices;
    // The status was read without the admin token, so the shim left out the
    // devices and the ticked IDs (#6984, condition 3).
    bool announceDevicesHidden{false};
    // The request this status answers carried an admin token. Set by
    // TailnetShimClient, not parsed: with announceDevicesHidden, the shim
    // didn't accept that token.
    bool readWithToken{false};
};

// A provisioning reply. authUrl is set for a sign-in by QR code (no auth
// key): the URL to show until the radio is signed in. error is a failure the
// container hit after issuing the token, which the caller must still keep.
struct TailnetShimProvisionReply {
    QString adminToken;
    QString authUrl;
    QString error;
    TailnetShimStatus status;
};

// What GET /v1/login returns to the admin-token holder.
struct TailnetShimLogin {
    QString state;
    QString authUrl;     // set while the radio waits for a sign-in
    QString keyExpiry;
};

// Pure helpers, separated from the transport so they can be unit-tested
// without sockets.
namespace tailnetshim {
std::optional<TailnetShimStatus> parseStatus(const QByteArray& json);
// Parses a provisioning reply: {"admin_token", "auth_url"?, "error"?, "status"}.
std::optional<TailnetShimProvisionReply> parseProvisionReply(const QByteArray& json);
std::optional<TailnetShimLogin> parseLoginReply(const QByteArray& json);
// The sign-in URL if it is one to show: https, a host, no spaces, bounded.
// The host isn't checked, so a self-hosted control server's URL works too.
QString checkedAuthUrl(const QString& url);
// Whether a container version signs in by QR code (0.5.0 and later).
bool supportsQrSignIn(const QString& version);

// The version this AetherSDR installs: the container's pin, or the legacy
// waveform's on a radio without a Waveform Processor.
QString pinnedVersion(bool native);

// True when `installed` is an older release than `pinned`, comparing
// major.minor.patch and ignoring a suffix such as "-native". False when
// either can't be read, so an unknown version never offers an update.
bool updateAvailable(const QString& installed, const QString& pinned);
// Legacy containers need no managed contract. Installed local control must
// explicitly support owner-preserving enrollment before any sign-in request.
bool supportsManagedEnrollment(const TailnetShimStatus& status);
bool supportsOwnerKeyReplacement(const TailnetShimStatus& status);
// Whether the Remote Access window should start the QR sign-in without being
// asked: the radio belongs to no tailnet (never provisioned, or a QR sign-in
// abandoned with its token or failed here), the container can, nothing is in
// flight, and
// the keychain has answered, so the token it holds is known and can't
// arrive after a new one.
bool shouldSignInUnasked(const TailnetShimStatus& status, bool tokenLoaded, bool haveToken,
                         bool busy, bool lanReachable, bool alreadyTried);
// Whether a status the window just received should be read again with the
// admin token: the shim left the devices out because the read went before
// the keychain answered, and the window holds the token now. Once until a
// status lists them, so a token the shim refuses can't keep it reading.
bool shouldRereadWithToken(const TailnetShimStatus& status, bool haveToken, bool alreadyReread);
// Why a status that leaves the devices out blocks the announcement card on
// a computer that holds the token. Saving from it would send an empty ticked
// list and erase the saved one (review of #7346). None when the devices are
// listed, or without a token, where the card's own reason covers it.
// ReadFailed: the status read after it failed, so nothing is on its way and
// "Reading…" would stay up for good.
enum class AnnounceDevicesBlock { None, Reading, TokenRefused, ReadFailed };
AnnounceDevicesBlock announceDevicesBlock(const TailnetShimStatus& status, bool haveToken,
                                          bool lastReadFailed = false);
// The shim announces to at most this many ticked devices (api.go
// validAnnounce); announceBody() keeps no more.
inline constexpr int kMaxAnnounceIds = 32;
// Whether a device's tick box can be changed under Only: an unticked box is
// disabled once kMaxAnnounceIds are ticked, so a tick can't vanish on Save.
bool announceTickEnabled(bool ticked, int tickedCount);
// The token the window keeps when the keychain answers: one it already
// holds (issued by a sign-in meanwhile) wins over the read.
QString tokenAfterKeychainRead(const QString& held, const QString& read);
// Correlates an authenticated reply without carrying its bearer token.
QByteArray credentialFingerprint(const QString& token);
QString parseError(const QByteArray& json);
// An empty authKey is left out, which asks for sign-in by QR code.
QByteArray provisionBody(const QString& authKey, const QString& hostname,
                         const QStringList& allow, const QStringList& routes = {},
                         bool shareDiscovered = true);
QByteArray sharingBody(const QStringList& routes, bool shareDiscovered);
// {"announce", "announce_to"}: a mode other than all/only/off becomes "all";
// only valid node IDs are kept, deduplicated, at most 32.
QByteArray announceBody(const QString& mode, const QStringList& ids);
// "KK7GWY FLEX-8600" -> "kk7gwy-flex-8600": a valid tailnet hostname.
QString suggestedHostname(const QString& nickname);
// Splits a comma- or whitespace-separated allowlist into entries.
QStringList splitAllowList(const QString& text);
}  // namespace tailnetshim

// Talks to the shim's provisioning API over the LAN. The auth key passes
// through provision() and is not retained anywhere. The admin token is
// returned to the caller to store (TailnetShimTokenStore). Both cross the LAN
// in the clear (plain HTTP to the radio's LAN address, as RFC #6271 §6 and
// ruling D3 accept): the key is single-use and spent within seconds, and the
// API refuses callers that aren't on a private LAN.
class TailnetShimClient : public QObject {
    Q_OBJECT
public:
    explicit TailnetShimClient(QObject* parent = nullptr, QNetworkAccessManager* network = nullptr);
    // The injected transport must outlive this client.
    TailnetShimClient(QNetworkAccessManager& network, QObject* parent = nullptr);

    // Same-user provisioning/installation admission across windows/processes,
    // independent of the credential-store lease. Retain through credential saves.
    static std::shared_ptr<void> acquireProvisioningLease(const QString& radioSerial);

    void setRadioAddress(const QHostAddress& address) { m_address = address; }
    // Retire earlier observations when a control changes remote identity,
    // including managed operations that retain the same owner credential.
    void retirePendingReplies();
    [[nodiscard]] quint64 replyGeneration() const { return m_replyGeneration; }

    // With the admin token the status names the tailnet's devices; without
    // it the shim leaves them out (announceDevicesHidden).
    void fetchStatus(const QString& adminToken = {});
    void fetchLogin(const QString& adminToken);
    void provision(const QString& authKey, const QString& hostname,
                   const QStringList& allow, const QStringList& routes,
                   bool shareDiscovered, const QString& adminToken);
    void setSharing(const QStringList& routes, bool shareDiscovered, const QString& adminToken);
    void setAnnounce(const QString& mode, const QStringList& ids, const QString& adminToken);
    void signOut(const QString& adminToken);
    // Explicit request or confirmation of the exact previously saved candidate.
    // No retries or credential-store mutations are performed by this transport.
    bool replaceOwnerKey(const QString& installationId, const QString& savedCandidate, const QString& adminToken);

signals:
    void statusReceived(const AetherSDR::TailnetShimStatus& status);
    void signedOut(const AetherSDR::TailnetShimStatus& status);
    void provisioned(const AetherSDR::TailnetShimProvisionReply& reply);
    void loginReceived(const AetherSDR::TailnetShimLogin& login);
    void ownerKeyConfirmed(const AetherSDR::aetherpd::OwnerKeyReceipt& receipt);
    // operation is "status", "login", "provision", "sharing", "announce", "signout" or "owner-key". unauthorized
    // is true when the shim refused the admin token.
    void requestFailed(const QString& operation, const QString& message, bool unauthorized,
                       const QByteArray& credentialFingerprint);

private:
    QNetworkReply* send(const QString& method, const QString& path,
                        const QByteArray& body, const QString& adminToken);
    void handle(QNetworkReply* reply, const QString& operation,
                std::optional<aetherpd::OwnerKeyReceipt> expectedOwner = std::nullopt);

    QNetworkAccessManager m_nam;
    QPointer<QNetworkAccessManager> m_network{&m_nam};
    QHostAddress m_address;
    QPointer<QNetworkReply> m_statusReply;   // the status request in flight, if any
    QPointer<QNetworkReply> m_loginReply;    // the login request in flight, if any
    QPointer<QNetworkReply> m_ownerKeyReply;
    quint64 m_replyGeneration{0};
};

}  // namespace AetherSDR
