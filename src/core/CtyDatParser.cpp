#include "CtyDatParser.h"

#include <QFile>
#include <QTextStream>
#include <QRegularExpression>
#include <algorithm>
#include <utility>

namespace AetherSDR {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// An entry's overrides follow its prefix or call: "(CQ)[ITU]<lat/lon>{continent}~UTC~".
static int overridesStart(const QString& entry)
{
    static const QRegularExpression start(R"([(\[<{~])");
    return static_cast<int>(entry.indexOf(start));
}

static QString overrideValue(const QString& overrides, QChar open, QChar close)
{
    const qsizetype pos = overrides.indexOf(open);
    if (pos < 0) return {};
    const qsizetype end = overrides.indexOf(close, pos + 1);
    return end < 0 ? QString() : overrides.mid(pos + 1, end - pos - 1).trimmed();
}

// A copy of the entity with an entry's overrides applied. A malformed value is ignored.
static DxccEntity withOverrides(DxccEntity entity, const QString& overrides)
{
    bool ok = false;
    const int cqZone = overrideValue(overrides, '(', ')').toInt(&ok);
    if (ok) entity.cqZone = cqZone;
    const int ituZone = overrideValue(overrides, '[', ']').toInt(&ok);
    if (ok) entity.ituZone = ituZone;
    const QString continent = overrideValue(overrides, '{', '}');
    if (!continent.isEmpty()) entity.continent = continent.toUpper();
    const QStringList position = overrideValue(overrides, '<', '>').split('/');
    if (position.size() == 2) {
        bool lonOk = false;
        const double lat = position[0].toDouble(&ok);
        const double lon = position[1].toDouble(&lonOk);
        if (ok && lonOk) {
            entity.latitude = lat;
            entity.longitude = -lon;   // west-positive in the file, as in the header
            entity.hasLatLon = true;
        }
    }
    return entity;
}

// cty.dat marks a WAE-only entity with '*' but doesn't say which DXCC entity it belongs to.
static QString dxccParent(const QString& primaryPrefix)
{
    static const QHash<QString, QString> parents{
        {QStringLiteral("*4U1V"), QStringLiteral("OE")},   // Vienna Intl Ctr: Austria
        {QStringLiteral("*GM/S"), QStringLiteral("GM")},   // Shetland Islands: Scotland
        {QStringLiteral("*IG9"),  QStringLiteral("I")},    // African Italy: Italy
        {QStringLiteral("*IT9"),  QStringLiteral("I")},    // Sicily: Italy
        {QStringLiteral("*JW/B"), QStringLiteral("JW")},   // Bear Island: Svalbard
        {QStringLiteral("*TA1"),  QStringLiteral("TA")},   // European Turkey: Turkey
    };
    return parents.value(primaryPrefix, primaryPrefix);
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool CtyDatParser::loadFromFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return false;
    QTextStream ts(&f);
    QStringList lines;
    while (!ts.atEnd())
        lines.append(ts.readLine());
    parse(lines);
    return isLoaded();
}

bool CtyDatParser::loadFromResource(const QString& resourcePath)
{
    QFile f(resourcePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return false;
    QTextStream ts(&f);
    QStringList lines;
    while (!ts.atEnd())
        lines.append(ts.readLine());
    parse(lines);
    return isLoaded();
}

// cty.dat format:
//   Entity Name:  CQ:  ITU:  Continent:  lat:  lon:  tz:  PrimaryPrefix:
//       alias1,alias2,=EXACT1,=EXACT2;
// Overrides in (), [], <> or {} on an alias apply to what it matches; '=' marks an exact call.
void CtyDatParser::parse(const QStringList& lines)
{
    m_exactMatch.clear();
    m_prefixTable.clear();
    m_overridden.clear();
    m_entityByPrefix.clear();
    m_maxPrefixLen = 0;

    // We accumulate alias lines until we hit a new entity header.
    DxccEntity current;
    bool inEntity = false;
    QString aliasBuffer;

    auto commitEntity = [&]() {
        if (!inEntity || current.primaryPrefix.isEmpty())
            return;

        m_entityByPrefix.insert(current.primaryPrefix, current);

        // Parse accumulated alias buffer
        QString buf = aliasBuffer;
        buf.remove('\n');
        buf.remove('\r');
        // Remove trailing semicolon
        buf = buf.trimmed();
        if (buf.endsWith(';')) buf.chop(1);

        const QStringList tokens = buf.split(',', Qt::SkipEmptyParts);
        for (const QString& raw : tokens) {
            const QString tok = raw.trimmed();
            if (tok.isEmpty()) continue;

            const bool exact = tok.startsWith('=');
            const QString entry = exact ? tok.mid(1) : tok;
            const int cut = overridesStart(entry);
            const QString key = (cut < 0 ? entry : entry.left(cut)).trimmed().toUpper();
            // The first entity listing a call or prefix keeps it: 4U1VIC is listed under
            // Vienna Intl Ctr, then again under Austria.
            if (key.isEmpty() || m_exactMatch.contains(key) || m_prefixTable.contains(key))
                continue;
            if (exact) {
                m_exactMatch.insert(key, current.primaryPrefix);
            } else {
                m_prefixTable.insert(key, current.primaryPrefix);
                m_maxPrefixLen = std::max(m_maxPrefixLen, (int)key.length());
            }
            if (cut >= 0)
                m_overridden.insert(key, withOverrides(current, entry.mid(cut)));
        }
    };

    // Regex for header line: "Entity Name:  CQ:  ITU:  Cont:  lat:  lon:  tz:  Prefix:"
    // Fields are colon-separated on the first line.
    static const QRegularExpression headerRe(
        R"(^([^:]+):\s*(\d+):\s*(\d+):\s*(\w+):\s*([\d\.\-]+):\s*([\d\.\-]+):\s*[\d\.\-]+:\s*([^:]+):)");

    for (const QString& line : lines) {
        // Header line — doesn't start with whitespace
        if (!line.isEmpty() && line[0] != ' ' && line[0] != '\t') {
            // Commit previous entity
            commitEntity();

            auto m = headerRe.match(line);
            if (!m.hasMatch()) {
                inEntity = false;
                continue;
            }

            current = DxccEntity{};
            current.name         = m.captured(1).trimmed();
            current.cqZone       = m.captured(2).toInt();
            current.ituZone      = m.captured(3).toInt();
            current.continent    = m.captured(4).trimmed();
            {
                // cty.dat longitude is west-positive; flip to east-positive
                // so it composes with everything else in the app.
                bool okLat = false, okLon = false;
                const double lat = m.captured(5).toDouble(&okLat);
                const double lon = m.captured(6).toDouble(&okLon);
                if (okLat && okLon) {
                    current.latitude  = lat;
                    current.longitude = -lon;
                    current.hasLatLon = true;
                }
            }
            const QString primary = m.captured(7).trimmed();
            current.primaryPrefix = primary.toUpper();
            current.displayPrefix = primary.startsWith('*') ? primary.mid(1) : primary;
            current.dxccPrefix = dxccParent(current.primaryPrefix);
            // Remove trailing slash variants like "3D2/c" -> use as-is (sub-entities get own primary prefix)
            inEntity = true;
            aliasBuffer.clear();
        } else if (inEntity) {
            // Continuation line with aliases
            aliasBuffer += line;
        }
    }
    // Commit the last entity
    commitEntity();
}

// ---------------------------------------------------------------------------
// Callsign resolution
// ---------------------------------------------------------------------------

// The parts of a call that can decide its entity, the likelier first: the shorter side
// of a compound call, then the other. PJ4/W1XX and W1XX/PJ4 are PJ4 first, W1XX/R and
// W1XX/4 are only W1XX, W1XX/KH6/P is KH6 first.
static std::pair<QString, QString> decidingParts(QString call)
{
    // WSJT-X's Radio.cpp non_prefix_suffix. Trailing ones are dropped first, so a third
    // part doesn't change which of the other two is the shorter.
    // BCN is added: a beacon, not China's BC.
    static const QRegularExpression suffix(R"(\A([0-9AMPQR]|QRP|F[DF]|[AM]M|L[HT]|LGT|BCN)\z)");
    qsizetype slash = call.lastIndexOf('/');
    while (slash >= 0 && call.size() - slash <= 4 && suffix.match(call.mid(slash + 1)).hasMatch()) {
        call.truncate(slash);
        slash = call.lastIndexOf('/');
    }
    slash = call.indexOf('/');
    if (slash < 0) return {call, {}};
    const QString left = call.left(slash);
    const QString right = call.mid(slash + 1);
    return right.size() < left.size() ? std::pair{right, left} : std::pair{left, right};
}

QString CtyDatParser::matchedPrefix(const QString& call) const
{
    for (int len = std::min(m_maxPrefixLen, (int)call.length()); len >= 1; --len) {
        const QString prefix = call.left(len);
        if (!m_prefixTable.contains(prefix)) continue;
        // cty.dat can't express this one: only 2x2 KG4 calls (KG4AB) are Guantanamo Bay.
        if (prefix == QLatin1String("KG4") && call.size() != 3 && call.size() != 5
            && m_prefixTable.contains(QStringLiteral("K")))
            return QStringLiteral("K");
        return prefix;
    }
    return {};
}

QString CtyDatParser::matchedEntry(const QString& callsign) const
{
    const QString call = callsign.trimmed().toUpper();

    // Maritime and aeronautical mobiles are in no entity.
    if (call.endsWith(QLatin1String("/MM")) || call.endsWith(QLatin1String("/AM")))
        return {};

    // 1. Exact match first, on the whole call: cty.dat lists some with a suffix (=GB3LER/B).
    if (m_exactMatch.contains(call)) return call;

    // 2. Longest-prefix match. A part that is no prefix leaves it to the other: a beacon's
    //    W1AW/B is W1AW. (WSJT-X finds no entity there.) But 1S/W1ABC is not W1ABC: 1S
    //    names Spratly, although cty.dat doesn't list it as a prefix.
    const auto [first, second] = decidingParts(call);
    const QString prefix = matchedPrefix(first);
    return prefix.isEmpty() && !m_entityByPrefix.contains(first) ? matchedPrefix(second) : prefix;
}

QString CtyDatParser::resolveDxccPrefix(const QString& callsign) const
{
    const DxccEntity* entity = entityForCallsign(callsign);
    return entity ? entity->dxccPrefix : QString();
}

const DxccEntity* CtyDatParser::entityByPrefix(const QString& primaryPrefix) const
{
    auto it = m_entityByPrefix.find(primaryPrefix.toUpper());
    if (it == m_entityByPrefix.end()) return nullptr;
    return &it.value();
}

const DxccEntity* CtyDatParser::entityForCallsign(const QString& callsign) const
{
    const QString entry = matchedEntry(callsign);
    if (entry.isEmpty()) return nullptr;
    if (auto it = m_overridden.constFind(entry); it != m_overridden.cend())
        return &it.value();
    const auto exact = m_exactMatch.constFind(entry);
    return entityByPrefix(exact != m_exactMatch.cend() ? exact.value() : m_prefixTable.value(entry));
}

} // namespace AetherSDR
