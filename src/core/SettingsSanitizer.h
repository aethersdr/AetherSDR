#pragma once

#include <QJsonValue>
#include <QString>

class QJsonObject;

namespace AetherSDR {

// Secret-safe rendering of the settings store for diagnostics (the support
// bundle's settings section, the Settings Browser's Export Sanitized and
// `AetherSDR --config export`).
//
// The store itself must never contain credentials (RFC #4603 proposal E — they
// live in the OS keychain), so redaction here is defense-in-depth: it protects
// dumps taken from stores written by older builds or third-party forks, and it
// is RECURSIVE — a credential-shaped field nested inside a JSON document value
// (e.g. an api key inside a feature's config object) is redacted even though
// the row's own key looks harmless.
namespace SettingsSanitizer {

// True when a key/field name looks credential-bearing.
bool isSecretKey(const QString& key);

// True when the document contains a credential-shaped FIELD at any depth.
bool containsSecretField(const QJsonObject& doc);

// True exactly when redactedValue(key, value) masks something: the key is
// secret-shaped, the value is a JSON document with a credential-shaped field,
// or the value starts like JSON, does not parse, and a word in it is
// secret-shaped. A view that masks a row makes it read-only, and an operator
// write that would be masked is refused, so both decide with this.
bool hidesSecret(const QString& key, const QString& value);

// Redact `value` for display under `key`: whole-value redaction when the key
// is secret-shaped, recursive field redaction when the value is a JSON
// document, whole-value redaction when it is damaged JSON that hidesSecret()
// flags, verbatim otherwise.
QString redactedValue(const QString& key, const QString& value);

// The same pair for a radio-scoped feature document's stored text. A document
// is always meant to be a JSON object, so stored text that does not parse is
// judged by its words whatever it starts with.
bool documentHidesSecret(const QString& feature, const QString& stored);
QString redactedDocument(const QString& feature, const QString& stored);

// A document as the dump and `--config features` print it: redacted, with
// account identities masked too (see maskPersonalFields()).
QString sanitizedDocument(const QString& feature, const QString& stored);

// How the dump and `--config features` name a radio_settings row.
QString documentLabel(const QString& family, const QString& radioId,
                      const QString& feature, int schemaVersion);

// Full sanitized dump of the loaded AppSettings instance (app, station and
// radio scopes), one "key<TAB>value" per line under "## section" headers.
// Each line goes through redactPii() to scrub home paths and serials.
// Diagnostic output — NOT a restorable backup.
QString dump();

// Replaces account identities (email, user name) at any depth with
// "[REDACTED]". Not secrets, but never for public bundles or observers.
QJsonValue maskPersonalFields(const QJsonValue& value);

} // namespace SettingsSanitizer

} // namespace AetherSDR
