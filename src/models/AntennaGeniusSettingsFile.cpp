#include "AntennaGeniusSettingsFile.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QList>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace AetherSDR {

namespace {

using Fields = AntennaGeniusSettingsFile::Fields;
using Records = AntennaGeniusSettingsFile::Records;

constexpr int kMaxAntennas = 8;          // the layout for a stacked pair is not known
constexpr int kMaxBand = 15;
constexpr int kMaxListed = 64;           // groups, and outputs in all groups
constexpr int kMaxId = 255;
constexpr int kMaxNameLength = 64;
constexpr double kMaxMask = 0xFFFF;
constexpr double kMaxFrequencyMhz = 100000.0;
constexpr double kMaxHotkey = 0xFFFFFFFF;
constexpr int kStateWords = 4;
constexpr double kMaxLowRelays = 0x7FFFFFFF;  // how the utility writes relay 32 is not known
constexpr double kMaxHighRelays = 0xFFFF;     // relays 33 to 48

QString keyFor(const char* object, int id)
{
    return QStringLiteral("%1 %2").arg(QLatin1String(object)).arg(id);
}

QString hexText(quint64 value, int width)
{
    return QStringLiteral("%1").arg(value, width, 16, QLatin1Char('0')).toUpper();
}

std::optional<qint64> wholeNumber(const QJsonValue& value, double low, double high)
{
    const double number = value.toDouble(-1.0);
    if (!value.isDouble() || !(number >= low) || !(number <= high) || std::floor(number) != number) {
        return std::nullopt;
    }
    return static_cast<qint64>(number);
}

QList<int> idsOf(const Records& records, const char* object)
{
    const QString prefix = QLatin1String(object) + QLatin1Char(' ');
    QList<int> ids;
    for (auto it = records.cbegin(); it != records.cend(); ++it) {
        if (it.key().startsWith(prefix)) {
            ids.append(it.key().mid(prefix.size()).toInt());
        }
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

QString quoted(const QString& text)
{
    QString out(QLatin1Char('"'));
    for (const QChar c : text) {
        if (c == QLatin1Char('"') || c == QLatin1Char('\\')) {
            out += QLatin1Char('\\');
            out += c;
        } else if (c.unicode() < 0x20) {
            out += QStringLiteral("\\u%1").arg(static_cast<uint>(c.unicode()), 4, 16, QLatin1Char('0'));
        } else {
            out += c;
        }
    }
    return out + QLatin1Char('"');
}

QString shownName(const Fields& fields)
{
    return fields.value(QStringLiteral("name")).replace(QLatin1Char('_'), QLatin1Char(' '));
}

QString jsonBool(const Fields& fields, const QString& field)
{
    return fields.value(field) == QLatin1String("1") ? QStringLiteral("true") : QStringLiteral("false");
}

} // namespace

bool AntennaGeniusSettingsFile::isNameCharacter(QChar c)
{
    return c == QLatin1Char(' ')
        || (c.isPrint() && !c.isSpace() && c != QLatin1Char('|') && c != QLatin1Char('='));
}

AntennaGeniusSettingsFile::Contents
AntennaGeniusSettingsFile::read(const QByteArray& json, const Records& device, QString* error)
{
    Contents result;
    bool failed = false;
    const auto fail = [&](const QString& text) {
        if (!failed) {
            failed = true;
            *error = text;
        }
    };
    error->clear();
    if (json.size() > kMaxBytes) {
        fail(tr("The file is too large to be Antenna Genius settings."));
        return {};
    }
    QJsonParseError parsing;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parsing);
    if (parsing.error != QJsonParseError::NoError || !document.isObject()) {
        fail(tr("The file is not an Antenna Genius settings file."));
        return {};
    }
    const QJsonObject root = document.object();

    const auto noteUnknown = [&result](const QJsonObject& object, const QStringList& known) {
        for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
            result.unknownFields = result.unknownFields || !known.contains(it.key());
        }
    };
    const auto number = [&fail](const QJsonObject& object, const char* field, double low, double high,
                                const QString& what) -> qint64 {
        const std::optional<qint64> value = wholeNumber(object.value(QLatin1String(field)), low, high);
        if (!value) {
            fail(tr("%1 is missing or out of range for %2.").arg(QLatin1String(field), what));
        }
        return value.value_or(0);
    };
    const auto flag = [&fail](const QJsonObject& object, const char* field, const QString& what) {
        const QJsonValue value = object.value(QLatin1String(field));
        if (!value.isBool()) {
            fail(tr("%1 is missing or out of range for %2.").arg(QLatin1String(field), what));
        }
        return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    };
    const auto name = [&fail, &device](const QJsonObject& object, const QString& what) {
        const QJsonValue value = object.value(QLatin1String("Name"));
        const QString text = value.toString();
        if (!value.isString() || text.size() > kMaxNameLength) {
            fail(tr("The name of %1 is missing or too long.").arg(what));
            return QString();
        }
        // Apply refuses a blank name unless the device already has it.
        if (text.trimmed().isEmpty()
            && (!device.contains(what) || text != shownName(device.value(what)))) {
            fail(tr("The name of %1 is empty.").arg(what));
            return QString();
        }
        if (!std::all_of(text.cbegin(), text.cend(), isNameCharacter)) {
            fail(tr("The name of %1 contains a character the Antenna Genius cannot store.").arg(what));
            return QString();
        }
        return text;
    };
    // The entries of a list, each with an ID that is new and in range.
    const auto entries = [&](const QJsonValue& list, const char* field, const char* object, int maxId,
                             bool onDevice, const auto& each) {
        if (!list.isArray()) {
            fail(tr("%1 is not a list.").arg(QLatin1String(field)));
            return;
        }
        const QJsonArray array = list.toArray();
        if (array.size() > kMaxListed) {
            fail(tr("%1 has too many entries.").arg(QLatin1String(field)));
            return;
        }
        for (const QJsonValue& value : array) {
            const QJsonObject entry = value.toObject();
            const int id = static_cast<int>(number(entry, "Index", 1, maxId,
                                                   tr("an entry in %1").arg(QLatin1String(field))));
            const QString key = keyFor(object, id);
            if (!failed && result.records.contains(key)) {
                fail(tr("The file lists %1 twice.").arg(key));
            }
            if (!failed && onDevice && !device.contains(key)) {
                fail(tr("The file has %1, which this Antenna Genius does not have.").arg(key));
            }
            if (failed) {
                return;
            }
            each(entry, id, key);
            if (failed) {
                return;
            }
        }
    };

    const QString antennasField = QStringLiteral("Antennas");
    const QString bandsField = QStringLiteral("Bands");
    const QString groupsField = QStringLiteral("OutputGroups");
    noteUnknown(root, {antennasField, bandsField, groupsField});
    if (!root.contains(antennasField) && !root.contains(bandsField) && !root.contains(groupsField)) {
        fail(tr("The file is not an Antenna Genius settings file."));
    }
    if (!failed && root.contains(antennasField)) {
        entries(root.value(antennasField), "Antennas", "antenna", kMaxAntennas, true,
                [&](const QJsonObject& entry, int, const QString& key) {
            noteUnknown(entry, {QStringLiteral("Index"), QStringLiteral("Name"), QStringLiteral("TX"),
                                QStringLiteral("RX"), QStringLiteral("Inband"), QStringLiteral("Hotkey")});
            if (entry.contains(QLatin1String("Hotkey"))) {
                number(entry, "Hotkey", 0, kMaxHotkey, key);
            }
            const auto mask = [&](const char* field) {
                return hexText(static_cast<quint64>(number(entry, field, 0, kMaxMask, key)), 4);
            };
            result.records.insert(key, {{QStringLiteral("name"), name(entry, key)},
                                        {QStringLiteral("tx"), mask("TX")},
                                        {QStringLiteral("rx"), mask("RX")},
                                        {QStringLiteral("inband"), mask("Inband")}});
        });
    }
    if (!failed && root.contains(bandsField)) {
        entries(root.value(bandsField), "Bands", "band", kMaxBand, true,
                [&](const QJsonObject& entry, int, const QString& key) {
            noteUnknown(entry, {QStringLiteral("Index"), QStringLiteral("Name"),
                                QStringLiteral("FreqStart"), QStringLiteral("FreqStop")});
            const double start = entry.value(QLatin1String("FreqStart")).toDouble(-1.0);
            const double stop = entry.value(QLatin1String("FreqStop")).toDouble(-1.0);
            if (!(start >= 0.0) || !(stop >= start) || !(stop <= kMaxFrequencyMhz)) {
                fail(tr("The start and stop frequencies of %1 are missing or out of range.").arg(key));
            }
            result.records.insert(key, {{QStringLiteral("name"), name(entry, key)},
                                        {QStringLiteral("freq_start"), QString::number(start, 'f', 6)},
                                        {QStringLiteral("freq_stop"), QString::number(stop, 'f', 6)}});
        });
    }
    int outputs = 0;
    if (!failed && root.contains(groupsField)) {
        result.hasGroups = true;
        entries(root.value(groupsField), "OutputGroups", "group", kMaxId, false,
                [&](const QJsonObject& entry, int groupId, const QString& key) {
            noteUnknown(entry, {QStringLiteral("Index"), QStringLiteral("Name"), QStringLiteral("Mode"),
                                QStringLiteral("Antenna"), QStringLiteral("AntennaItem"),
                                QStringLiteral("Bands"), QStringLiteral("AllowNone"),
                                QStringLiteral("Outputs")});
            const bool byAntenna = number(entry, "Mode", 0, 1, key) == 1;
            const int antenna = static_cast<int>(number(entry, "Antenna", 0, kMaxAntennas, key));
            const qint64 bands = number(entry, "Bands", 0, kMaxMask, key);
            if (byAntenna && antenna > 0 && !device.contains(keyFor("antenna", antenna))) {
                fail(tr("%1 is missing or out of range for %2.").arg(QStringLiteral("Antenna"), key));
            }
            Fields group{{QStringLiteral("in_use"), QStringLiteral("1")},
                         {QStringLiteral("name"), name(entry, key)},
                         {QStringLiteral("mode"), byAntenna ? QStringLiteral("ANT")
                                                            : QStringLiteral("BAND")},
                         {QStringLiteral("allow_none"), flag(entry, "AllowNone", key)}};
            if (byAntenna) {
                group.insert(QStringLiteral("antenna"), QString::number(antenna));
            } else {
                group.insert(QStringLiteral("bands"), hexText(static_cast<quint64>(bands), 4));
            }
            result.records.insert(key, group);
            if (failed) {
                return;
            }
            entries(entry.value(QLatin1String("Outputs")), "Outputs", "output", kMaxId, false,
                    [&](const QJsonObject& output, int, const QString& outputKey) {
                noteUnknown(output, {QStringLiteral("Index"), QStringLiteral("Name"),
                                     QStringLiteral("Mask"), QStringLiteral("State"),
                                     QStringLiteral("ToggleRX")});
                if (++outputs > kMaxListed) {
                    fail(tr("%1 has too many entries.").arg(QStringLiteral("Outputs")));
                }
                const auto words = [&](const char* field, double maxLow, double maxHigh) -> quint64 {
                    const QJsonValue value = output.value(QLatin1String(field));
                    const QJsonArray array = value.toArray();
                    if (!value.isArray() || array.size() != kStateWords) {
                        fail(tr("%1 is missing or out of range for %2.")
                                 .arg(QLatin1String(field), outputKey));
                        return 0;
                    }
                    const auto low = wholeNumber(array.at(0), 0, maxLow);
                    const auto high = wholeNumber(array.at(1), 0, maxHigh);
                    if (!low || !high || !wholeNumber(array.at(2), 0, 0)
                        || !wholeNumber(array.at(3), 0, 0)) {
                        fail(tr("%1 of %2 uses relays or a mask that AetherSDR cannot import yet.")
                                 .arg(QLatin1String(field), outputKey));
                        return 0;
                    }
                    return static_cast<quint64>(*low) | (static_cast<quint64>(*high) << 32);
                };
                words("Mask", 0, 0);
                result.records.insert(outputKey, {
                    {QStringLiteral("in_use"), QStringLiteral("1")},
                    {QStringLiteral("group"), QString::number(groupId)},
                    {QStringLiteral("name"), name(output, outputKey)},
                    {QStringLiteral("state"), hexText(words("State", kMaxLowRelays, kMaxHighRelays), 2)},
                    {QStringLiteral("trx"), flag(output, "ToggleRX", outputKey)}});
            });
        });
    }
    return failed ? Contents{} : result;
}

QByteArray AntennaGeniusSettingsFile::write(const Records& device, QString* error, int* skippedOutputs)
{
    error->clear();
    const auto fail = [error](const QString& text) {
        if (error->isEmpty()) {
            *error = text;
        }
    };
    const auto hex = [&fail](const Fields& fields, const char* field, quint64 high,
                             const QString& key) -> quint64 {
        const QString text = fields.value(QLatin1String(field));
        bool ok = false;
        const quint64 value = text.toULongLong(&ok, 16);
        if ((!ok && !text.isEmpty()) || value > high) {
            fail(tr("The %1 value of %2 cannot be exported.").arg(QLatin1String(field), key));
            return 0;
        }
        return value;
    };
    const QList<int> antennaIds = idsOf(device, "antenna");
    if (antennaIds.isEmpty() || antennaIds.last() > kMaxAntennas) {
        fail(tr("Only an Antenna Genius with up to %1 antennas can be exported.").arg(kMaxAntennas));
        return {};
    }

    QMap<int, QString> antennas;
    for (const int id : antennaIds) {
        const QString key = keyFor("antenna", id);
        const Fields fields = device.value(key);
        antennas.insert(id, QStringLiteral("{\"Index\":%1,\"Name\":").arg(id) + quoted(shownName(fields))
            + QStringLiteral(",\"TX\":%1,\"RX\":%2,\"Inband\":%3,\"Hotkey\":%4}")
                  .arg(hex(fields, "tx", 0xFFFF, key)).arg(hex(fields, "rx", 0xFFFF, key))
                  .arg(hex(fields, "inband", 0xFFFF, key)).arg(hex(fields, "hotkey", 0xFFFFFFFF, key)));
    }

    QStringList bands;
    for (const int id : idsOf(device, "band")) {
        if (id == 0) {
            continue; // "no band"; the utility leaves it out
        }
        const Fields fields = device.value(keyFor("band", id));
        bands.append(QStringLiteral("{\"Index\":%1,\"Name\":").arg(id) + quoted(shownName(fields))
            + QStringLiteral(",\"FreqStart\":%1,\"FreqStop\":%2}")
                  .arg(fields.value(QStringLiteral("freq_start")).toDouble(), 0, 'f', 6)
                  .arg(fields.value(QStringLiteral("freq_stop")).toDouble(), 0, 'f', 6));
    }

    QMap<int, QStringList> outputs;
    for (const int id : idsOf(device, "output")) {
        const QString key = keyFor("output", id);
        const Fields fields = device.value(key);
        if (fields.value(QStringLiteral("in_use")) != QLatin1String("1")) {
            continue;
        }
        const quint64 state = hex(fields, "state", 0xFFFFFFFFFFFF, key);
        if (state & 0x80000000U) {
            fail(tr("%1 uses relay 32, which AetherSDR cannot export yet.").arg(key));
        }
        hex(fields, "mask", 0, key);
        outputs[fields.value(QStringLiteral("group")).toInt()].append(
            QStringLiteral("{\"Index\":%1,\"Name\":").arg(id) + quoted(shownName(fields))
            + QStringLiteral(",\"Mask\":[0,0,0,0],\"State\":[%1,%2,0,0],\"ToggleRX\":%3}")
                  .arg(state & 0xFFFFFFFFU).arg(state >> 32).arg(jsonBool(fields, QStringLiteral("trx"))));
    }

    QStringList groups;
    for (const int id : idsOf(device, "group")) {
        const QString key = keyFor("group", id);
        const Fields fields = device.value(key);
        if (fields.value(QStringLiteral("in_use")) != QLatin1String("1")) {
            continue;
        }
        const QString mode = fields.value(QStringLiteral("mode"));
        const bool byAntenna = mode == QLatin1String("ANT");
        if (!byAntenna && mode != QLatin1String("BAND")) {
            fail(tr("The %1 value of %2 cannot be exported.").arg(QStringLiteral("mode"), key));
        }
        const int antenna = byAntenna ? fields.value(QStringLiteral("antenna")).toInt() : 0;
        groups.append(QStringLiteral("{\"Index\":%1,\"Name\":").arg(id) + quoted(shownName(fields))
            + QStringLiteral(",\"Mode\":%1,\"Antenna\":%2,\"AntennaItem\":")
                  .arg(byAntenna ? 1 : 0).arg(antenna)
            + antennas.value(antenna, QStringLiteral("null"))
            + QStringLiteral(",\"Bands\":%1,\"AllowNone\":%2,\"Outputs\":[")
                  .arg(byAntenna ? 0 : hex(fields, "bands", 0xFFFF, key))
                  .arg(jsonBool(fields, QStringLiteral("allow_none")))
            + outputs.take(id).join(QLatin1Char(',')) + QStringLiteral("]}"));
    }
    if (!error->isEmpty()) {
        return {};
    }
    if (skippedOutputs) {
        *skippedOutputs = 0;
        for (const QStringList& orphans : std::as_const(outputs)) {
            *skippedOutputs += static_cast<int>(orphans.size());
        }
    }
    const QChar comma = QLatin1Char(',');
    return (QStringLiteral("{\"Antennas\":[") + QStringList(antennas.values()).join(comma)
            + QStringLiteral("],\"Bands\":[") + bands.join(comma)
            + QStringLiteral("],\"OutputGroups\":[") + groups.join(comma)
            + QStringLiteral("]}")).toUtf8();
}

} // namespace AetherSDR
