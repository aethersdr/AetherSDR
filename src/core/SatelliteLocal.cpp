#include "SatelliteLocal.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QSet>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimeZone>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("SatelliteLocal", text);
}

double unixOf(const QDateTime& t)
{
    return static_cast<double>(t.toMSecsSinceEpoch()) / 1000.0;
}

QDateTime timeOf(double unixSeconds)
{
    return QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(std::llround(unixSeconds * 1000.0)),
                                          QTimeZone::UTC);
}

// "2026-12-24T01:12:53.028864", always UTC, with or without a Z.
std::optional<double> ommEpoch(QString text)
{
    text = text.trimmed();
    if (text.endsWith(QLatin1Char('Z'))) {
        text.chop(1);
    }
    const int dot = text.indexOf(QLatin1Char('.'));
    double fraction = 0.0;
    if (dot >= 0) {
        // Digits only: toDouble would also take an exponent ("5e300"), "nan"
        // and "inf", and a set with such an epoch would win as the newest.
        const QString digits = text.mid(dot + 1);
        if (digits.isEmpty() || digits.size() > 12
            || !std::all_of(digits.begin(), digits.end(), [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); })) {
            return std::nullopt;
        }
        fraction = QStringLiteral("0.%1").arg(digits).toDouble();
        text.truncate(dot);
    }
    // Read as UTC from the start. Read as local time and relabelled, an hour
    // that the local clock skips in spring would be invalid or moved.
    if (text.size() != 19) {
        return std::nullopt;        // yyyy-MM-ddTHH:mm:ss, nothing shorter or with an offset
    }
    const QDateTime t = QDateTime::fromString(text + QLatin1Char('Z'), Qt::ISODate);
    if (!t.isValid()) {
        return std::nullopt;
    }
    return static_cast<double>(t.toSecsSinceEpoch()) + fraction;
}

struct OmmFields {
    QString name, epoch, meanMotion, ecc, incl, raan, argp, meanAnom, bstar, catalog;
};

bool addOmm(const OmmFields& f, SatelliteLocal::ElementFile& out)
{
    bool ok[8] = {};
    const auto epoch = ommEpoch(f.epoch);
    const double meanMotion = f.meanMotion.toDouble(&ok[0]);
    const double ecc = f.ecc.toDouble(&ok[1]);
    const double incl = f.incl.toDouble(&ok[2]);
    const double raan = f.raan.toDouble(&ok[3]);
    const double argp = f.argp.toDouble(&ok[4]);
    const double meanAnom = f.meanAnom.toDouble(&ok[5]);
    const double bstar = f.bstar.toDouble(&ok[6]);
    const int catalog = f.catalog.toInt(&ok[7]);
    if (!epoch || !std::all_of(std::begin(ok), std::end(ok), [](bool b) { return b; })) {
        return false;
    }
    satcore::Elements el{};
    const QByteArray name = f.name.trimmed().left(24).toLatin1();
    if (satcore::fromFields(name.constData(), catalog, *epoch, meanMotion, ecc, incl, raan, argp,
                            meanAnom, bstar, el) != satcore::Fault::None) {
        return false;
    }
    out.sets.append(el);
    return true;
}

// One CSV line; quotes are honoured because names may hold commas.
QStringList csvCells(const QString& line)
{
    QStringList cells;
    QString cell;
    bool quoted = false;
    for (const QChar c : line) {
        if (c == QLatin1Char('"')) {
            quoted = !quoted;
        } else if (c == QLatin1Char(',') && !quoted) {
            cells.append(cell);
            cell.clear();
        } else {
            cell.append(c);
        }
    }
    cells.append(cell);
    return cells;
}

QString text(const QJsonValue& v)
{
    return v.isDouble() ? QString::number(v.toDouble(), 'g', 17) : v.toString();
}

} // namespace

QVector<SatListEntry> SatelliteLocal::parseList(const QByteArray& json, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error) {
            *error = why;
        }
        return QVector<SatListEntry>{};
    };
    QJsonParseError parse{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parse);
    if (parse.error != QJsonParseError::NoError) {
        return fail(tr("The satellite list could not be read: %1").arg(parse.errorString()));
    }
    const QJsonArray array = doc.isArray() ? doc.array() : doc.object().value("satellites").toArray();
    QVector<SatListEntry> list;
    QSet<QString> seen;     // lower case: a user file may hold very many entries
    for (const QJsonValue& value : array) {
        const QJsonObject o = value.toObject();
        SatListEntry e;
        e.key = o.value("key").toString().simplified().left(24);
        if (e.key.isEmpty()) {
            return fail(tr("The satellite list has an entry with no key"));
        }
        if (seen.contains(e.key.toLower())) {
            return fail(tr("The satellite list has %1 twice").arg(e.key));
        }
        seen.insert(e.key.toLower());
        e.display = o.value("display").toString(e.key).simplified().left(24);
        e.elementsName = o.value("tle").toString().simplified();
        e.catalog = o.value("catalog").toInt();
        e.downKhz = std::max(0.0, o.value("downlink_khz").toDouble());
        e.upKhz = std::max(0.0, o.value("uplink_khz").toDouble());
        e.rxKhz = std::max(0.0, o.value("rx_khz").toDouble());
        e.downMode = o.value("down_mode").toString().simplified().left(12);
        e.upMode = o.value("up_mode").toString().simplified().left(12);
        e.inverting = o.value("xpdr").toString().trimmed().toUpper() == QLatin1String("REV");
        // Only a number counts: "67" as text is not a tone.
        if (o.value("tone_hz").isDouble()) {
            const double tone = o.value("tone_hz").toDouble();
            if (tone == 0.0 || (tone >= 60.0 && tone <= 260.0)) {
                e.toneHz = tone;
            }
        }
        e.note = o.value("note").toString().simplified().left(300);
        e.hidden = o.value("hidden").toBool();
        list.append(e);
    }
    return list;
}

QVector<SatListEntry> SatelliteLocal::mergeLists(const QVector<SatListEntry>& shipped,
                                                 const QVector<SatListEntry>& user)
{
    QVector<SatListEntry> out;
    const auto find = [](const QVector<SatListEntry>& in, const QString& key) {
        return std::find_if(in.begin(), in.end(), [&key](const SatListEntry& e) {
            return e.key.compare(key, Qt::CaseInsensitive) == 0;
        });
    };
    for (const SatListEntry& e : shipped) {
        const auto mine = find(user, e.key);
        if (mine == user.end()) {
            out.append(e);
        } else if (!mine->hidden) {
            out.append(*mine);
        }
    }
    for (const SatListEntry& e : user) {
        if (!e.hidden && find(shipped, e.key) == shipped.end()) {
            out.append(e);
        }
    }
    return out;
}

SatelliteLocal::ElementFile SatelliteLocal::parseElements(const QByteArray& data)
{
    ElementFile out;
    const QByteArray trimmed = data.trimmed();
    if (trimmed.startsWith('[') || trimmed.startsWith('{')) {
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed);
        const QJsonArray array = doc.isArray() ? doc.array() : QJsonArray{doc.object()};
        for (const QJsonValue& value : array) {
            if (out.sets.size() >= kMaxSets) {
                break;
            }
            const QJsonObject o = value.toObject();
            const OmmFields f{text(o.value("OBJECT_NAME")), text(o.value("EPOCH")),
                              text(o.value("MEAN_MOTION")), text(o.value("ECCENTRICITY")),
                              text(o.value("INCLINATION")), text(o.value("RA_OF_ASC_NODE")),
                              text(o.value("ARG_OF_PERICENTER")), text(o.value("MEAN_ANOMALY")),
                              text(o.value("BSTAR")), text(o.value("NORAD_CAT_ID"))};
            if (!addOmm(f, out)) {
                ++out.rejected;
            }
        }
    } else {
        const QStringList lines = QString::fromLatin1(trimmed).split(QLatin1Char('\n'));
        if (!lines.isEmpty() && lines.first().contains(QLatin1String("NORAD_CAT_ID"))) {
            const QStringList head = csvCells(lines.first().trimmed());
            const auto column = [&head](const char* name) {
                return static_cast<int>(head.indexOf(QLatin1String(name)));
            };
            const int cols[10] = {column("OBJECT_NAME"), column("EPOCH"), column("MEAN_MOTION"),
                                  column("ECCENTRICITY"), column("INCLINATION"), column("RA_OF_ASC_NODE"),
                                  column("ARG_OF_PERICENTER"), column("MEAN_ANOMALY"), column("BSTAR"),
                                  column("NORAD_CAT_ID")};
            const bool complete = std::all_of(std::begin(cols), std::end(cols), [](int c) { return c >= 0; });
            if (!complete) {
                // A column is missing: no row can be read. Say so in the count
                // rather than report an empty file with nothing wrong.
                for (int i = 1; i < lines.size() && out.rejected < kMaxSets; ++i) {
                    out.rejected += lines.at(i).trimmed().isEmpty() ? 0 : 1;
                }
            }
            for (int i = 1; complete && i < lines.size() && out.sets.size() < kMaxSets; ++i) {
                if (lines.at(i).trimmed().isEmpty()) {
                    continue;
                }
                const QStringList cells = csvCells(lines.at(i).trimmed());
                const auto cell = [&cells](int c) { return c < cells.size() ? cells.at(c) : QString(); };
                const OmmFields f{cell(cols[0]), cell(cols[1]), cell(cols[2]), cell(cols[3]), cell(cols[4]),
                                  cell(cols[5]), cell(cols[6]), cell(cols[7]), cell(cols[8]), cell(cols[9])};
                if (!addOmm(f, out)) {
                    ++out.rejected;
                }
            }
        } else {
            // Two-line sets, each with or without a name line above it.
            QString name;
            for (int i = 0; i < lines.size() && out.sets.size() < kMaxSets; ++i) {
                QString line = lines.at(i);
                while (line.endsWith(QLatin1Char('\r')) || line.endsWith(QLatin1Char(' '))) {
                    line.chop(1);
                }
                if (line.startsWith(QLatin1String("1 ")) && i + 1 < lines.size()
                    && lines.at(i + 1).startsWith(QLatin1String("2 "))) {
                    const QByteArray n = name.left(24).toLatin1();
                    const QByteArray l1 = line.toLatin1();
                    const QByteArray l2 = lines.at(i + 1).trimmed().toLatin1();
                    satcore::Elements el{};
                    if (l1.size() >= 69 && l2.size() >= 69
                        && satcore::parseTle(n.constData(), l1.constData(), l2.constData(), el)
                               == satcore::Fault::None) {
                        out.sets.append(el);
                    } else {
                        ++out.rejected;
                    }
                    name.clear();
                    ++i;
                } else if (!line.trimmed().isEmpty()) {
                    name = line.startsWith(QLatin1String("0 ")) ? line.mid(2).trimmed() : line.trimmed();
                }
            }
        }
    }
    double newest = 0.0;
    for (const satcore::Elements& el : out.sets) {
        newest = std::max(newest, el.epochUnix);
    }
    if (newest > 0.0) {
        out.newestEpoch = timeOf(newest);
    }
    return out;
}

std::optional<satcore::Station> SatelliteLocal::parseStation(const QString& input)
{
    const QString s = input.trimmed();
    if (s.contains(QLatin1Char(','))) {
        const QStringList parts = s.split(QLatin1Char(','));
        bool okLat = false;
        bool okLon = false;
        const double lat = parts.value(0).trimmed().toDouble(&okLat);
        const double lon = parts.value(1).trimmed().toDouble(&okLon);
        // Written as "in range" so that a NaN, for which every comparison is false, fails.
        if (parts.size() != 2 || !okLat || !okLon || !(std::abs(lat) <= 90.0) || !(std::abs(lon) <= 180.0)) {
            return std::nullopt;
        }
        return satcore::Station{lat, lon, 0.0};
    }
    // A locator: pairs of letters A-R, digits, letters a-x, digits, letters a-x.
    const QString loc = s.toUpper();
    if (loc.size() < 4 || loc.size() > 10 || loc.size() % 2 != 0) {
        return std::nullopt;
    }
    double lon = -180.0;
    double lat = -90.0;
    double lonStep = 20.0;
    double latStep = 10.0;
    for (int pair = 0; pair * 2 < loc.size(); ++pair) {
        const QChar a = loc.at(pair * 2);
        const QChar b = loc.at(pair * 2 + 1);
        const bool letters = pair % 2 == 0;
        const int base = pair == 0 ? 18 : (letters ? 24 : 10);
        const int ia = letters ? a.unicode() - 'A' : a.unicode() - '0';
        const int ib = letters ? b.unicode() - 'A' : b.unicode() - '0';
        if (ia < 0 || ia >= base || ib < 0 || ib >= base) {
            return std::nullopt;
        }
        if (pair > 0) {
            lonStep /= base;
            latStep /= base;
        }
        lon += ia * lonStep;
        lat += ib * latStep;
    }
    return satcore::Station{lat + latStep / 2.0, lon + lonStep / 2.0, 0.0};
}

void SatelliteLocal::setList(const QVector<SatListEntry>& list)
{
    m_list = list;
    rebuild();
}

void SatelliteLocal::setElements(const ElementFile& file)
{
    m_file = file;
    rebuild();
}

void SatelliteLocal::setStation(const std::optional<satcore::Station>& station)
{
    m_station = station;
}

void SatelliteLocal::rebuild()
{
    m_known.clear();
    m_withoutOrbit.clear();
    m_overLimit = 0;
    m_newestEpoch = {};
    double newest = 0.0;
    int listed = 0;
    for (const SatListEntry& entry : m_list) {
        if (entry.hidden) {
            continue;
        }
        if (++listed > kMaxSatellites) {
            ++m_overLimit;      // a user's list is as long as they make it
            continue;
        }
        // The catalogue number is the identity. Without one, the name: exactly
        // as the element file has it, or failing that its beginning ("RS-44"
        // for "RS-44 & BREEZE-KM R/B"). Among several sets, the newest wins.
        QVector<const satcore::Elements*> found;
        int bestRank = 0;
        for (const satcore::Elements& el : m_file.sets) {
            int rank = 0;
            if (entry.catalog > 0) {
                rank = el.catalog == entry.catalog ? 2 : 0;
            } else if (!entry.elementsName.isEmpty()) {
                const QString name = QString::fromLatin1(el.name).trimmed();
                rank = name.compare(entry.elementsName, Qt::CaseInsensitive) == 0 ? 2
                    : name.startsWith(entry.elementsName, Qt::CaseInsensitive) ? 1 : 0;
            }
            if (rank > bestRank) {
                found.clear();
                bestRank = rank;
            }
            if (rank > 0 && rank == bestRank) {
                found.append(&el);
            }
        }
        // Newest first. All of them are kept (a handful: one a source), so
        // that a set dated in the future cannot displace a good one; which is
        // used is decided against the clock when a pass is asked for.
        std::sort(found.begin(), found.end(), [](const satcore::Elements* a, const satcore::Elements* b) {
            return a->epochUnix > b->epochUnix;
        });
        Known known;
        known.entry = entry;
        for (const satcore::Elements* el : found) {
            satcore::Orbit orbit{};
            if (known.orbits.size() < 8 && satcore::initOrbit(*el, orbit) == satcore::Fault::None) {
                known.orbits.append(orbit);
            }
        }
        if (known.orbits.isEmpty()) {
            m_withoutOrbit.append(entry.key);
            continue;
        }
        newest = std::max(newest, known.orbits.first().el.epochUnix);
        m_known.append(known);
    }
    if (newest > 0.0) {
        m_newestEpoch = timeOf(newest);
    }
}

QString SatelliteLocal::displayName(const QString& key) const
{
    for (const SatListEntry& entry : m_list) {
        if (entry.key == key) {
            return entry.display.isEmpty() ? entry.key : entry.display;
        }
    }
    return key;
}

QString SatelliteLocal::notReady() const
{
    if (!m_station) {
        return tr("Enter where the station is, as a locator or as latitude, longitude");
    }
    if (m_list.isEmpty()) {
        return tr("The satellite list is empty");
    }
    if (m_file.sets.isEmpty()) {
        return tr("No orbit elements yet");
    }
    if (m_known.isEmpty()) {
        return tr("None of the listed satellites is in the orbit elements");
    }
    return {};
}

bool SatelliteLocal::elementsUsableAt(double epochUnix, double unixNow)
{
    const double age = unixNow - epochUnix;     // NaN fails both comparisons
    return age <= kMaxElementAgeDays * 86400.0 && age >= -kMaxElementAheadDays * 86400.0;
}

const satcore::Orbit* SatelliteLocal::usableOrbit(const Known& known, double unixNow)
{
    for (const satcore::Orbit& orbit : known.orbits) {
        if (elementsUsableAt(orbit.el.epochUnix, unixNow)) {
            return &orbit;
        }
    }
    return nullptr;
}

SatPassList SatelliteLocal::passes(const QDateTime& now, double minElDeg, double hours) const
{
    SatPassList state;
    state.at = now.toUTC();
    if (!notReady().isEmpty() || !now.isValid() || !std::isfinite(minElDeg) || !std::isfinite(hours)
        || !(hours > 0.0)) {
        state.newestEpoch = m_newestEpoch;
        return state;
    }
    hours = std::min(hours, kMaxHours);
    const double from = unixOf(now);
    const double until = from + hours * 3600.0;
    double newestUsed = 0.0;
    for (const Known& known : m_known) {
        const satcore::Orbit* usable = usableOrbit(known, from);
        if (!usable) {
            state.outOfDate.append(known.entry.key);
            continue;
        }
        const satcore::Orbit& orbit = *usable;
        newestUsed = std::max(newestUsed, orbit.el.epochUnix);
        double t = from;
        for (int n = 0; n < kMaxPassesPerSatellite && t < until; ++n) {
            satcore::Pass found{};
            if (!satcore::nextPass(orbit, *m_station, t, minElDeg, (until - t) / 3600.0, found)
                || found.aosUnix >= until) {
                break;
            }
            SatPass p;
            const SatListEntry& e = known.entry;
            p.key = e.key;
            p.name = e.display.isEmpty() ? e.key : e.display;
            p.aos = timeOf(found.aosUnix);
            p.los = timeOf(found.losUnix);
            p.aosAz = found.aosAzDeg;
            p.losAz = found.losAzDeg;
            p.peakAz = found.peakAzDeg;
            p.peakEl = found.peakElDeg;
            p.downlinkMhz = e.downKhz / 1000.0;
            p.uplinkMhz = e.upKhz / 1000.0;
            p.downMode = e.downMode;
            p.upMode = e.upMode;
            if (p.downlinkMhz <= 0.0 && e.rxKhz > 0.0) {
                p.downlinkMhz = e.rxKhz / 1000.0;
                p.downMode = tr("RX only");
                p.receiveOnly = true;
            }
            p.inverting = e.inverting;
            p.toneHz = e.toneHz;
            p.note = e.note;
            for (int i = 0; i < kTrackPoints; ++i) {
                const double at = found.aosUnix + (found.losUnix - found.aosUnix) * i / (kTrackPoints - 1);
                satcore::Look where{};
                if (satcore::look(orbit, *m_station, at, where) == satcore::Fault::None) {
                    p.track.append(QPointF(where.azDeg, where.elDeg));
                }
            }
            if (p.los > p.aos) {
                state.passes.append(p);
            }
            t = found.losUnix + 60.0;
        }
    }
    if (newestUsed > 0.0) {
        state.newestEpoch = timeOf(newestUsed);    // of the sets these passes came from
    }
    std::stable_sort(state.passes.begin(), state.passes.end(),
                     [](const SatPass& a, const SatPass& b) { return a.aos < b.aos; });
    return state;
}

std::optional<QPointF> SatelliteLocal::positionAt(const SatPass& pass, const QDateTime& t)
{
    if (pass.track.size() < 2 || t < pass.aos || t > pass.los) {
        return std::nullopt;
    }
    const double span = static_cast<double>(pass.aos.msecsTo(pass.los));
    if (span <= 0.0) {
        return std::nullopt;
    }
    const double at = pass.aos.msecsTo(t) / span * (pass.track.size() - 1);
    const int i = std::min(static_cast<int>(at), static_cast<int>(pass.track.size()) - 2);
    const double f = at - i;
    const QPointF a = pass.track.at(i);
    const QPointF b = pass.track.at(i + 1);
    // Shortest way round, so a pass across north does not swing through south.
    const double dAz = std::remainder(b.x() - a.x(), 360.0);
    const double az = std::fmod(a.x() + dAz * f + 360.0, 360.0);
    return QPointF(az, a.y() + (b.y() - a.y()) * f);
}

QVector<SatPass> SatelliteLocal::passesFrom(const SatPassList& list, const QDateTime& t, int count)
{
    QVector<SatPass> out;
    for (const SatPass& pass : list.passes) {
        if (out.size() < count && t < pass.los) {
            out.append(pass);
        }
    }
    return out;
}

std::optional<SatLive> SatelliteLocal::live(const QString& key, const QDateTime& now) const
{
    if (!m_station) {
        return std::nullopt;
    }
    for (const Known& known : m_known) {
        if (known.entry.key.compare(key, Qt::CaseInsensitive) != 0) {     // as the list merge compares
            continue;
        }
        // No frequency from a set that is out of date: it would be wrong by kHz.
        const satcore::Orbit* orbit = usableOrbit(known, unixOf(now));
        satcore::Look where{};
        if (!orbit || satcore::look(*orbit, *m_station, unixOf(now), where) != satcore::Fault::None) {
            return std::nullopt;
        }
        const double downRest = (known.entry.downKhz > 0.0 ? known.entry.downKhz : known.entry.rxKhz) * 1000.0;
        if (downRest <= 0.0) {
            return std::nullopt;
        }
        SatLive live;
        live.at = now.toUTC();
        live.downlinkHz = satcore::downlinkHz(downRest, where.rangeRateKmS);
        live.uplinkHz = known.entry.upKhz > 0.0
            ? satcore::uplinkHz(known.entry.upKhz * 1000.0, where.rangeRateKmS) : 0.0;
        return live;
    }
    return std::nullopt;
}

} // namespace AetherSDR
