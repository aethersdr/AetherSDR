#pragma once

#include <QLatin1String>
#include <QString>

namespace AetherSDR {

// The single source of truth for which settings names are credentials (RFC
// #4603: QtKeychain is the only persistent credential store). The code that
// enforces it is listed in docs/agents/settings.md.
namespace SettingsCredentialPolicy {

// Legacy flat settings keys that hold a credential. Keychain service for all
// of them is "AetherSDR", matching MqttSettings / AutomationBridgeSettings.
struct FlatCredential {
    const char* settingsKey;  // legacy flat AppSettings key
    const char* keychainKey;  // key within the "AetherSDR" keychain service
};
inline constexpr FlatCredential kFlatCredentials[] = {
    {"AutomationBridgeToken", "automation_bridge_token"},
    {"MqttPass",              "mqtt_password"},
    {"AsrRemoteApiKey",       "asr_remote_api_key"},
    // Reserved names: AppSettings diverts imported plaintext values into its
    // session vault, rejects direct setValue() writes, and omits them on export.
    // These new peripheral codes have no trusted endpoint in old imports, so
    // the desktop vault never sends an imported unbound code automatically.
    {"tgxl_auth_code",        "tgxl_auth_code"},
    {"TGXL_AuthCode",         "tgxl_auth_code"},
    {"pgxl_auth_code",        "pgxl_auth_code"},
    {"PGXL_AuthCode",         "pgxl_auth_code"},
    {"antenna_genius_auth_code", "antenna_genius_auth_code"},
    {"AG_AuthCode",           "antenna_genius_auth_code"},
};

// Credential-bearing FIELDS inside feature-owned JSON document values.
struct DocFieldCredential {
    const char* docKey;       // the settings key holding the document
    const char* field;        // the credential field inside it
    const char* keychainKey;
};
inline constexpr DocFieldCredential kDocFieldCredentials[] = {
    {"CopyAssist", "AsrRemoteApiKey", "asr_remote_api_key"},
    // Icom network password. IcomSettings deliberately has no password field
    // and IcomCredentials owns the keychain, so nothing should ever write this
    // — the entry is defence in depth, and it is worth having because the Icom
    // protocol obfuscates rather than encrypts the password, so a copy leaking
    // into an exported settings file is a real exposure.
    {"Icom", "Password", "icom_password"},
};

// Named connection credentials are keychain-only. Reserve the dynamic keys
// at the settings seam too, so an import or CLI write cannot persist them.
struct ScopedCredential {
    const char* prefix;
    const char* suffix;
};
inline constexpr ScopedCredential kSmartLinkCredential{"smartlink/", "/refresh_token"};
inline constexpr ScopedCredential kIcomCredential{"icom/", "/password"};
inline constexpr ScopedCredential kAetherPDVersionCredential{"aetherpd/version/", "/record"};
inline constexpr ScopedCredential kAetherPDControlCredential{"aetherpd/control/", "/owner_token"};
inline constexpr ScopedCredential kAetherPDControlCandidate{"aetherpd/control/", "/candidate_token"};
inline constexpr ScopedCredential kAetherPDFirstCredential{"aetherpd/first/", "/admin_token"};
inline constexpr ScopedCredential kAetherPDRemovalCredential{"aetherpd/removal/", "/owner_token"};
inline constexpr ScopedCredential kAetherPDOwnerCandidate{"aetherpd/owner/", "/candidate_token"};
// A remote aetherd's bearer token, keyed by the engine's certificate
// fingerprint (docs/aetherd-remote-backend.md, *Storage*).
inline constexpr ScopedCredential kAetherdCredential{"aetherd/", "/token"};
inline constexpr ScopedCredential kScopedCredentials[] = {
    kSmartLinkCredential, kIcomCredential, kAetherdCredential,
    kAetherPDVersionCredential, kAetherPDControlCredential, kAetherPDControlCandidate,
    kAetherPDFirstCredential, kAetherPDOwnerCandidate, kAetherPDRemovalCredential};

inline QString scopedCredentialKey(const ScopedCredential& type, const QString& id)
{
    return QLatin1String(type.prefix) + id + QLatin1String(type.suffix);
}

inline QString smartLinkCredentialKey(const QString& id)
{
    return id.isEmpty() || id == QLatin1String("legacy") ? QStringLiteral("smartlink_refresh_token")
        : scopedCredentialKey(kSmartLinkCredential, id);
}

inline QString icomCredentialKey(const QString& id)
{
    return scopedCredentialKey(kIcomCredential, id);
}

inline QString aetherdCredentialKey(const QString& engineId)
{
    return scopedCredentialKey(kAetherdCredential, engineId);
}

inline bool isScopedCredentialKey(const QString& key)
{
    for (const auto& entry : kScopedCredentials) {
        const QString prefix = QLatin1String(entry.prefix);
        const QString suffix = QLatin1String(entry.suffix);
        if (key.startsWith(prefix) && key.endsWith(suffix)
            && key.size() == prefix.size() + 64 + suffix.size()) {
            return true;
        }
    }
    return false;
}

// Exact-name check: is `key` one of the known flat credential keys?
inline bool isFlatCredentialKey(const QString& key)
{
    if (isScopedCredentialKey(key)) { return true; }
    for (const auto& entry : kFlatCredentials) {
        if (key == QLatin1String(entry.settingsKey)) {
            return true;
        }
    }
    return false;
}

// Keychain key for a flat credential settings key (empty when `key` isn't one).
inline QString keychainKeyForFlat(const QString& key)
{
    if (isScopedCredentialKey(key)) { return key; }
    for (const auto& entry : kFlatCredentials) {
        if (key == QLatin1String(entry.settingsKey)) {
            return QLatin1String(entry.keychainKey);
        }
    }
    return {};
}

// Does `key` hold a document with known credential fields?
inline bool isCredentialDocKey(const QString& key)
{
    for (const auto& entry : kDocFieldCredentials) {
        if (key == QLatin1String(entry.docKey)) {
            return true;
        }
    }
    return false;
}

} // namespace SettingsCredentialPolicy

} // namespace AetherSDR
