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

bool looksLikeJson(const QString& value)
{
    const QString trimmed = value.trimmed();
    return trimmed.startsWith(QLatin1Char('{')) || trimmed.startsWith(QLatin1Char('['));
}

// Null when `text` is not a JSON object or array.
QJsonDocument parseJson(const QString& text)
{
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8().trimmed(), &parseError);
    return parseError.error == QJsonParseError::NoError ? doc : QJsonDocument();
}

QString compact(const QJsonDocument& doc)
{
    return QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
}

// Text that does not parse has no field names to judge, so every run of word
// characters in it is judged as if it were one.
bool anyWord(const QString& text, bool (*isName)(const QString&))
{
    static const QRegularExpression word(QStringLiteral("\\w+"));
    QRegularExpressionMatchIterator it = word.globalMatch(text);
    while (it.hasNext()) {
        if (isName(it.next().captured(0))) {
            return true;
        }
    }
    return false;
}

// `alwaysJson`: the text is a feature document, so damage is judged even when
// it no longer starts like JSON.
bool textHidesSecret(const QString& text, bool alwaysJson)
{
    if (!alwaysJson && !looksLikeJson(text)) {
        return false;
    }
    const QJsonDocument doc = parseJson(text);
    if (doc.isNull()) {
        return anyWord(text, isSecretKey);
    }
    return doc.isObject() ? containsSecretField(doc.object())
                          : valueContainsSecretField(doc.array());
}

QJsonDocument redactedJson(const QJsonDocument& doc)
{
    return doc.isArray() ? QJsonDocument(redactJsonValue(doc.array()).toArray())
                         : QJsonDocument(redactJsonObject(doc.object()));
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
    // SmartLink also stores the account email as its display name.
    if (value.isString()) {
        const QString label = value.toString();
        const qsizetype at = label.indexOf(QLatin1Char('@'));
        if (at > 0 && at + 1 < label.size()) { return kRedacted; }
    }
    return value;
}

// Masks account identities in text that redaction has already passed.
QString maskPersonalText(const QString& text, bool alwaysJson)
{
    if (!alwaysJson && !looksLikeJson(text)) { return text; }
    const QJsonDocument doc = parseJson(text);
    if (doc.isNull()) { return anyWord(text, isPersonalKey) ? kRedacted : text; }
    const QJsonValue masked = maskPersonal(doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object()));
    return compact(masked.isArray() ? QJsonDocument(masked.toArray()) : QJsonDocument(masked.toObject()));
}

QString dumpValue(const QString& key, const QString& value)
{
    if (isPersonalKey(key) && !value.isEmpty()) { return kRedacted; }
    return maskPersonalText(redactedValue(key, value), false);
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

bool hidesSecret(const QString& key, const QString& value)
{
    return isSecretKey(key) || textHidesSecret(value, false);
}

QString redactedValue(const QString& key, const QString& value)
{
    if (isSecretKey(key)) {
        return kRedacted;
    }
    if (!looksLikeJson(value)) {
        return value;
    }
    // A secret-shaped FIELD inside an innocuously-named row is masked too.
    const QJsonDocument doc = parseJson(value);
    if (doc.isNull()) {
        return anyWord(value, isSecretKey) ? kRedacted : value;
    }
    return compact(redactedJson(doc));
}

bool documentHidesSecret(const QString& feature, const QString& stored)
{
    return isSecretKey(feature) || textHidesSecret(stored, true);
}

QString redactedDocument(const QString& feature, const QString& stored)
{
    if (!documentHidesSecret(feature, stored)) {
        return stored;
    }
    const QJsonDocument doc = parseJson(stored);
    return isSecretKey(feature) || doc.isNull() ? kRedacted : compact(redactedJson(doc));
}

QString sanitizedDocument(const QString& feature, const QString& stored)
{
    if (isPersonalKey(feature) && !stored.isEmpty()) {
        return kRedacted;
    }
    return maskPersonalText(redactedDocument(feature, stored), true);
}

QString documentLabel(const QString& family, const QString& radioId,
                      const QString& feature, int schemaVersion)
{
    return QStringLiteral("%1/%2/%3@v%4")
        .arg(family, radioId.isEmpty() ? QStringLiteral("<family>") : radioId, feature)
        .arg(schemaVersion);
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

    const QList<AppSettings::RadioFeatureEntry> radioRows = s.radioFeatureEntriesForDiagnostics();
    if (!radioRows.isEmpty()) {
        out += QStringLiteral("## radio_settings\n");
        for (const auto& row : radioRows) {
            out += documentLabel(row.family, row.radioId, row.feature, row.schemaVersion)
                   + QLatin1Char('\t') + sanitizedDocument(row.feature, row.value) + QLatin1Char('\n');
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
