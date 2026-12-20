// IcomCIV — settings and credentials.
//
// The load-bearing assertion is the SECURITY one: the Icom network password
// must never reach the settings database. RFC #4603 proposal E makes QtKeychain
// the only persistent credential store, and AppSettings enforces it at the
// setValue() seam rather than by caller discipline.
//
// That matters more for this radio than for most. The Icom protocol does not
// encrypt the password — it passes it through a fixed, trivially reversible
// substitution table — so anyone with a LAN packet capture
// already has it. We cannot fix the radio; what we can avoid is writing the
// same secret into a settings file that gets attached to bug reports.
//
// Runs in its own process: AppSettings is a process-wide singleton.

#include "TestSettingsProfile.h"

#include "core/AppSettings.h"
#include "core/SettingsCredentialPolicy.h"
#include "core/backends/icom/IcomCredentials.h"
#include "core/backends/icom/IcomProtocol.h"
#include "core/backends/icom/IcomSettings.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdio>

using namespace AetherSDR;

static int g_failures = 0;
static void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

int main(int argc, char** argv)
{
    // BEFORE QCoreApplication and before the first AppSettings touch — the
    // profile redirects the settings home, and Qt caches those paths.
    TestSettingsProfile profile(QStringLiteral("icom-settings-test"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    // ---- the non-secret document round-trips ------------------------------
    IcomSettings::reset();
    check(!IcomSettings::standbyOnDisconnect(), "standby defaults off");
    AppSettings::instance().setValue(QStringLiteral("Icom"),
                                     QStringLiteral(R"({"wakeOnConnect":true})"));
    check(IcomSettings::wakeOnConnect() && !IcomSettings::standbyOnDisconnect(),
          "a saved wake-only preference does not authorize standby");
    IcomSettings::setStandbyOnDisconnect(true);
    check(IcomSettings::wakeOnConnect() && IcomSettings::standbyOnDisconnect(),
          "enabling standby preserves the wake preference");
    IcomSettings::setWakeOnConnect(false);
    check(!IcomSettings::wakeOnConnect() && IcomSettings::standbyOnDisconnect(),
          "disabling wake preserves an explicit standby preference");
    IcomSettings::setStandbyOnDisconnect(false);
    check(!IcomSettings::standbyOnDisconnect(), "standby can be turned off independently");

    // Every Icom connect saves the region combo. The default (Japan / other)
    // is the absence of an entry, so an IC-705 connect stores nothing.
    IcomSettings::setIc7110Market("ic-705.local", 50001, "");
    check(!QJsonDocument::fromJson(AppSettings::instance().value(QStringLiteral("Icom")).toString().toUtf8())
               .object().contains(QStringLiteral("ic7110Markets")),
          "saving the default region for a new endpoint writes no ic7110Markets entry");
    IcomSettings::setIc7110Market("Station.local", 50001, "US");
    IcomSettings::setIc7110Market("station.local", 55110, "EU");
    check(IcomSettings::ic7110Market("station.local", 50001) == "US"
              && IcomSettings::ic7110Market("Station.local", 55110) == "EU"
              && IcomSettings::ic7110Market("other.local", 50001).isEmpty(),
          "receive market survives case differences and stays scoped to the endpoint");
    IcomSettings::setIc7110Market("station.local", 50001, "");
    check(IcomSettings::ic7110Market("station.local", 50001).isEmpty()
              && IcomSettings::ic7110Market("station.local", 55110) == "EU",
          "restoring Japanese limits leaves other stations untouched");
    check(IcomSettings::username().isEmpty(), "no username by default");
    check(IcomSettings::defaultBasePort() == icom::kControlPort,
          "the UI default is the ordinary Icom control port");
    check(IcomSettings::maximumBasePort() == 65533,
          "a sequential triplet leaves room for base plus two");
    check(IcomSettings::usesDefaultPorts(), "the default triplet is reported as standard");
    check(IcomSettings::controlPort() == icom::kControlPort, "default control port 50001");
    check(IcomSettings::serialPort() == icom::kSerialPort, "default serial port 50002");
    check(IcomSettings::audioPort() == icom::kAudioPort, "default audio port 50003");
    check(IcomSettings::civAddress() == 0xA4, "default CI-V address is the IC-705's 0xA4");

    IcomSettings::setUsername(QStringLiteral("beer"));
    IcomSettings::setLastHost(QStringLiteral("ic-705.local"));
    IcomSettings::setPorts(51001, 51002, 51003);
    IcomSettings::setCivAddress(0xB6);
    check(IcomSettings::username() == QStringLiteral("beer"), "username round-trips");
    check(IcomSettings::lastHost() == QStringLiteral("ic-705.local"), "host round-trips");
    check(IcomSettings::serialPort() == 51002, "ports round-trip");
    check(!IcomSettings::usesDefaultPorts(), "a custom triplet is not reported as standard");
    check(IcomSettings::civAddress() == 0xB6, "the MK2's address round-trips");

    // Hostname and IPv4 normalization: trim whitespace, strip [...] brackets and
    // trailing DNS root dot, lowercase hostnames, canonicalize IPv4, and reject
    // control characters or internal whitespace.
    check(IcomSettings::normalizeHost(QStringLiteral("  IC7300.Example.LOCAL.  "))
              == QStringLiteral("ic7300.example.local"),
          "FQDN normalizes case, whitespace, and trailing dot");
    check(IcomSettings::normalizeHost(QStringLiteral("[ic-705.local]"))
              == QStringLiteral("ic-705.local"),
          "bracketed hostname strips brackets");
    check(IcomSettings::normalizeHost(QStringLiteral("[192.0.002.50]"))
              == QStringLiteral("192.0.2.50"),
          "bracketed IPv4 canonicalizes cleanly");
    check(IcomSettings::normalizeHost(QStringLiteral("bad host\n")).isEmpty(),
          "whitespace and control characters are rejected at boundary");
    check(IcomSettings::normalizeHost(QStringLiteral("[]")).isEmpty(),
          "empty brackets are rejected");

    check(IcomSettings::normalizeHost(QStringLiteral("b\u00fccher.example."))
              == QStringLiteral("xn--bcher-kva.example"),
          "international hostnames and their ASCII form share an identity");
    check(IcomSettings::normalizeHost(QStringLiteral("a..b")).isEmpty()
              && IcomSettings::normalizeHost(QStringLiteral("a.-b")).isEmpty()
              && IcomSettings::normalizeHost(QString(64, QLatin1Char('a')) + ".test").isEmpty(),
          "malformed and overlong DNS labels are refused");
    const auto storedIcom = [] {
        return QJsonDocument::fromJson(AppSettings::instance().value("Icom").toString().toUtf8()).object();
    };
    const QJsonObject beforeInvalidMarket = storedIcom();
    IcomSettings::setIc7110Market(QStringLiteral("bad host"), 50001, QStringLiteral("EU"));
    check(storedIcom() == beforeInvalidMarket && IcomSettings::ic7110Market("bad host", 50001).isEmpty(),
          "invalid host cannot create or read a market key");
    IcomSettings::setLastHost(QStringLiteral("  [Radio.Example.LOCAL.]  "));
    check(storedIcom().value("lastHost").toString() == QStringLiteral("radio.example.local"),
          "the stored last host is normalized before reading it back");
    check(IcomSettings::lastHost() == QStringLiteral("radio.example.local"),
          "lastHost persists normalized FQDN without overwriting with IP");
    IcomSettings::setLastHost(QStringLiteral("  198.51.100.20  "));
    check(IcomSettings::lastHost() == QStringLiteral("198.51.100.20"),
          "lastHost persists canonical IPv4");
    IcomSettings::setLastHost(QStringLiteral("bad\nhost"));
    check(IcomSettings::lastHost().isEmpty() && !storedIcom().contains("lastHost"),
          "invalid lastHost clears the stored field");
    IcomSettings::setIc7110Market(QStringLiteral("[Radio.Example.LOCAL]"), 50001, QStringLiteral("US"));
    check(IcomSettings::ic7110Market(QStringLiteral("radio.example.local"), 50001)
              == QStringLiteral("US"),
          "endpoint market lookup normalizes bracketed and mixed-case hostnames");

    IcomSettings::setBasePort(52001);
    check(IcomSettings::controlPort() == 52001, "custom base port becomes control");
    check(IcomSettings::serialPort() == 52002, "custom base plus one becomes CI-V");
    check(IcomSettings::audioPort() == 52003, "custom base plus two becomes audio");

    IcomSettings::setBasePort(65534);
    check(IcomSettings::usesDefaultPorts(), "a base that cannot fit three ports fails safe");

    // A hand-edited or truncated file must not command a nonsense port — 0 in
    // particular would bind an ephemeral local port and then tell the radio to
    // answer on a different one (Principle VII).
    AppSettings::instance().setValue(
        QStringLiteral("Icom"),
        QStringLiteral(R"({"controlPort":0,"serialPort":99999,"civAddress":0})"));
    check(IcomSettings::controlPort() == icom::kControlPort, "port 0 falls back to the default");
    check(IcomSettings::serialPort() == icom::kSerialPort, "an out-of-range port falls back too");
    check(IcomSettings::civAddress() == 0xA4, "and so does a zero CI-V address");

    // ---- THE SECURITY PROPERTY --------------------------------------------
    //
    // ("Icom", "Password") is registered in SettingsCredentialPolicy, so a
    // document carrying one is stripped at the AppSettings seam. Nothing in
    // this backend writes it — the entry is defence in depth against a future
    // caller who does.
    check(SettingsCredentialPolicy::isCredentialDocKey(QStringLiteral("Icom")),
          "the Icom document is registered as credential-bearing");

    AppSettings::instance().setValue(
        QStringLiteral("Icom"),
        QStringLiteral(R"({"username":"beer","Password":"beerbeer"})"));

    const QString stored =
        AppSettings::instance().value(QStringLiteral("Icom"), QString{}).toString();
    check(!stored.contains(QStringLiteral("beerbeer")),
          "THE PASSWORD IS NOT IN THE SETTINGS STORE");
    const QJsonObject obj = QJsonDocument::fromJson(stored.toUtf8()).object();
    check(!obj.contains(QStringLiteral("Password")),
          "the Password field is stripped from the document entirely");
    check(obj.value(QStringLiteral("username")).toString() == QStringLiteral("beer"),
          "while the non-secret fields around it survive");

    // The stripped secret is diverted to the session vault so a legacy caller
    // keeps working for this process; its feature owns moving it to the
    // keychain. One-shot by design, hence take.
    check(AppSettings::instance().takeSessionCredential(QStringLiteral("icom_password"))
              == QStringLiteral("beerbeer"),
          "and is diverted to the session vault rather than dropped");

    // ---- the credential cache the connect path reads ----------------------
    IcomCredentials::clearSession();
    check(IcomCredentials::sessionPassword().isEmpty(), "the session cache starts empty");

    // setSessionPassword is the "typed but not saved" path — it must NOT reach
    // the keychain, and it must be readable synchronously, because the connect
    // path (including auto-reconnect) cannot block on a keyring.
    IcomCredentials::setSessionPassword(QStringLiteral("s3cret"));
    check(IcomCredentials::sessionPassword() == QStringLiteral("s3cret"),
          "a typed password is readable synchronously on the connect path");

    IcomCredentials::clearSession();
    check(IcomCredentials::sessionPassword().isEmpty(), "and clearing forgets it");

    // save() primes the cache BEFORE the async keychain job, so a connect
    // issued in the same breath as the save cannot authenticate with an empty
    // password. Asserted without waiting for the keychain precisely because the
    // point is that it does not have to.
    IcomCredentials::save(QStringLiteral("beerbeer"));
    check(IcomCredentials::sessionPassword() == QStringLiteral("beerbeer"),
          "save() primes the cache synchronously — the connect path cannot race the keyring");
    IcomCredentials::clearSession();

    if (g_failures == 0)
        std::printf("icom_settings_test: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
