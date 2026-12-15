#include "SettingsSanitizer.h"

#include "AppSettings.h"
#include "AsyncLogWriter.h"  // redactPii
#include "SettingsCredentialPolicy.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QStringList>

namespace AetherSDR {
namespace SettingsSanitizer {

namespace {

const QString kRedacted = QStringLiteral("[REDACTED]");

QJsonValue redactJsonValue(const QJsonValue& value);

QJsonObject redactJsonObject(const QJsonObject& obj)
{
    QJsonObject out;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (isSecretKey(it.key())) {
            out.insert(it.key(), kRedacted);
        } else {
            out.insert(it.key(), redactJsonValue(it.value()));
        }
    }
    return out;
}

QJsonValue redactJsonValue(const QJsonValue& value)
{
    if (value.isObject()) {
        return redactJsonObject(value.toObject());
    }
    if (value.isArray()) {
        QJsonArray out;
        const QJsonArray in = value.toArray();
        for (const QJsonValue& element : in) {
            out.append(redactJsonValue(element));
        }
        return out;
    }
    return value;
}

bool valueContainsSecretField(const QJsonValue& value)
{
    if (value.isObject()) {
        return containsSecretField(value.toObject());
    }
    if (value.isArray()) {
        const QJsonArray in = value.toArray();
        for (const QJsonValue& element : in) {
            if (valueContainsSecretField(element)) {
                return true;
            }
        }
    }
    return false;
}

// Account identities are not secrets, but a support bundle is attached to
// public issues, so the dump masks them as well.
bool isPersonalKey(const QString& key)
{
    static const QRegularExpression personalPattern(
        QStringLiteral("email|user_?name"), QRegularExpression::CaseInsensitiveOption);
    return personalPattern.match(key).hasMatch();
}

QJsonValue maskPersonal(const QJsonValue& value);

}  // namespace

QJsonValue maskPersonalFields(const QJsonValue& value) { return maskPersonal(value); }

namespace {

QJsonValue maskPersonal(const QJsonValue& value)
{
    if (value.isObject()) {
        QJsonObject out;
        const QJsonObject in = value.toObject();
        for (auto it = in.constBegin(); it != in.constEnd(); ++it) {
            out.insert(it.key(), isPersonalKey(it.key()) && !it.value().toString().isEmpty()
                ? QJsonValue(kRedacted) : maskPersonal(it.value()));
        }
        return out;
    }
    if (value.isArray()) {
        QJsonArray out;
        for (const QJsonValue& element : value.toArray()) { out.append(maskPersonal(element)); }
        return out;
    }
    return value;
}

QString dumpValue(const QString& key, const QString& value)
{
    if (isPersonalKey(key) && !value.isEmpty()) { return kRedacted; }
    const QString redacted = redactedValue(key, value);
    const QByteArray raw = redacted.toUtf8().trimmed();
    if (!raw.startsWith('{') && !raw.startsWith('[')) { return redacted; }
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || doc.isNull()) { return redacted; }
    const QJsonValue masked = maskPersonal(doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object()));
    return QString::fromUtf8((masked.isArray() ? QJsonDocument(masked.toArray()) : QJsonDocument(masked.toObject()))
        .toJson(QJsonDocument::Compact));
}

} // namespace

bool containsSecretField(const QJsonObject& doc)
{
    for (auto it = doc.constBegin(); it != doc.constEnd(); ++it) {
        if (isSecretKey(it.key()) || valueContainsSecretField(it.value())) {
            return true;
        }
    }
    return false;
}

bool isSecretKey(const QString& key)
{
    // Exact names first, derived from THE credential list — the shape regex
    // alone missed "MqttPass", the literal legacy name the exodus list itself
    // declared (PR #4612 review, K5PTB). Deriving from one table means a new
    // credential added to the policy is redacted here for free.
    if (SettingsCredentialPolicy::isFlatCredentialKey(key)) {
        return true;
    }
    for (const auto& entry : SettingsCredentialPolicy::kDocFieldCredentials) {
        if (key == QLatin1String(entry.field)) {
            return true;
        }
    }
    static const QRegularExpression secretPattern(
        QStringLiteral("token|password|passphrase|secret|auth0|refresh|"
                       "api_?key|credential|\\bpass\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return secretPattern.match(key).hasMatch();
}

QString redactedValue(const QString& key, const QString& value)
{
    if (isSecretKey(key)) {
        return kRedacted;
    }
    // Recursive redaction inside JSON document values: a secret-shaped FIELD
    // inside an innocuously-named row must not survive (e.g. an api key field
    // inside a feature config object).
    const QByteArray raw = value.toUtf8().trimmed();
    if (raw.startsWith('{') || raw.startsWith('[')) {
        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
        if (parseError.error == QJsonParseError::NoError && !doc.isNull()) {
            const QJsonDocument redacted =
                doc.isArray()
                    ? QJsonDocument(redactJsonValue(doc.array()).toArray())
                    : QJsonDocument(redactJsonObject(doc.object()));
            return QString::fromUtf8(redacted.toJson(QJsonDocument::Compact));
        }
    }
    return value;
}

QString dump()
{
    auto& s = AppSettings::instance();
    QString out;
    out += QStringLiteral("## app_settings\n");
    // Deterministic order for diffing between two bundles.
    const QStringList keys = [&s] {
        QStringList all;
        // AppSettings has no key-enumeration API by design; the dump goes
        // through the sanitizer-only enumeration hook below.
        all = s.allKeysForDiagnostics();
        all.sort();
        return all;
    }();
    for (const QString& key : keys) {
        out += key + QLatin1Char('\t')
               + dumpValue(key, s.value(key).toString()) + QLatin1Char('\n');
    }

    const QStringList stationKeys = [&s] {
        QStringList all = s.stationKeysForDiagnostics();
        all.sort();
        return all;
    }();
    if (!stationKeys.isEmpty()) {
        out += QStringLiteral("## station_settings (%1)\n").arg(s.stationName());
        for (const QString& key : stationKeys) {
            out += key + QLatin1Char('\t')
                   + dumpValue(key, s.stationValue(key).toString())
                   + QLatin1Char('\n');
        }
    }

    // The radio-scoped feature documents are part of "the whole store" too
    // (PR #4614 review) — same recursive redaction over each document.
    const auto radioRows = s.radioFeaturesForDiagnostics();
    if (!radioRows.isEmpty()) {
        out += QStringLiteral("## radio_settings\n");
        for (const auto& row : radioRows) {
            out += row.first + QLatin1Char('\t')
                   + dumpValue(row.first, row.second) + QLatin1Char('\n');
        }
    }

    // Every line is then scrubbed as a log line is: path settings name the
    // home directory, and radio feature rows are keyed by serial.
    QStringList lines = out.split(QLatin1Char('\n'));
    for (QString& line : lines) {
        line = redactPii(line);
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace SettingsSanitizer
} // namespace AetherSDR
