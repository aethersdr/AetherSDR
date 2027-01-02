#include "core/terrain/TerrainAntennaFile.h"

#include <QHash>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <vector>

namespace AetherSDR {
namespace {

constexpr double kRadPerDeg = std::numbers::pi / 180.0;

using Names = QHash<QString, double>;

// 4nec2's constants. A unit right behind a number multiplies it, as in 6.5ft.
Names constants()
{
    return {{QStringLiteral("pi"), std::numbers::pi}, {QStringLiteral("m"), 1.0},
            {QStringLiteral("cm"), 0.01}, {QStringLiteral("mm"), 0.001},
            {QStringLiteral("in"), 0.0254}, {QStringLiteral("ft"), 0.3048},
            {QStringLiteral("pf"), 1e-12}, {QStringLiteral("nf"), 1e-9},
            {QStringLiteral("uf"), 1e-6}, {QStringLiteral("nh"), 1e-9},
            {QStringLiteral("uh"), 1e-6}, {QStringLiteral("mh"), 1e-3}};
}

// Arithmetic with names and functions; angles are in degrees.
class Formula {
public:
    Formula(const QString& text, const Names& names)
        : m_text(text.toLower())
        , m_names(names)
    {
    }

    std::optional<double> value()
    {
        const double result = sum();
        skipSpace();
        return m_bad || m_at < m_text.size() || !std::isfinite(result)
            ? std::nullopt : std::optional(result);
    }

private:
    static constexpr int kDeepest = 50;

    void skipSpace()
    {
        while (m_at < m_text.size() && m_text[m_at].isSpace()) {
            ++m_at;
        }
    }
    bool take(char wanted)
    {
        skipSpace();
        if (m_at < m_text.size() && m_text[m_at] == QLatin1Char(wanted)) {
            ++m_at;
            return true;
        }
        return false;
    }
    double fail()
    {
        m_bad = true;
        m_at = m_text.size();
        return 0.0;
    }

    double sum()
    {
        double result = product();
        for (;;) {
            if (take('+')) {
                result += product();
            } else if (take('-')) {
                result -= product();
            } else {
                return result;
            }
        }
    }
    double product()
    {
        double result = signedPower();
        for (;;) {
            if (take('*')) {
                result *= signedPower();
            } else if (take('/')) {
                result /= signedPower();
            } else {
                return result;
            }
        }
    }
    double signedPower()
    {
        if (++m_depth > kDeepest) {
            return fail();
        }
        double result = 0.0;
        if (take('-')) {
            result = -signedPower();
        } else if (take('+')) {
            result = signedPower();
        } else {
            result = single();
            if (take('^')) {
                result = std::pow(result, signedPower());
            }
        }
        --m_depth;
        return result;
    }
    double single()
    {
        if (take('(')) {
            const double result = sum();
            return take(')') ? result : fail();
        }
        if (take('#')) {  // a wire gauge, as its radius in meters
            const double gauge = number();
            return 0.0000635 * std::pow(92.0, (36.0 - gauge) / 39.0);
        }
        skipSpace();
        if (m_at >= m_text.size()) {
            return fail();
        }
        const QChar next = m_text[m_at];
        if (next.isDigit() || next == QLatin1Char('.')) {
            const double result = number();
            return m_at < m_text.size() && m_text[m_at].isLetter() ? result * named() : result;
        }
        return next.isLetter() || next == QLatin1Char('_') ? named() : fail();
    }
    double number()
    {
        const qsizetype from = m_at;
        const auto digits = [this] {
            const qsizetype before = m_at;
            while (m_at < m_text.size() && m_text[m_at].isDigit()) {
                ++m_at;
            }
            return m_at > before;
        };
        digits();
        if (m_at < m_text.size() && m_text[m_at] == QLatin1Char('.')) {
            ++m_at;
            digits();
        }
        QString text = m_text.mid(from, m_at - from);
        // An exponent, in Fortran's letters too, unless it is the start of a name.
        if (m_at < m_text.size() && (m_text[m_at] == QLatin1Char('e') || m_text[m_at] == QLatin1Char('d'))) {
            const qsizetype letter = m_at++;
            if (m_at < m_text.size() && (m_text[m_at] == QLatin1Char('+') || m_text[m_at] == QLatin1Char('-'))) {
                ++m_at;
            }
            if (digits()) {
                text += QLatin1Char('e') + m_text.mid(letter + 1, m_at - letter - 1);
            } else {
                m_at = letter;
            }
        }
        bool fine = false;
        const double result = text.toDouble(&fine);
        return fine ? result : fail();
    }
    double named()
    {
        const qsizetype from = m_at;
        while (m_at < m_text.size() && (m_text[m_at].isLetterOrNumber() || m_text[m_at] == QLatin1Char('_'))) {
            ++m_at;
        }
        const QString name = m_text.mid(from, m_at - from);
        if (take('(')) {
            const double x = sum();
            if (name == u"max" || name == u"min") {
                double best = x;
                while (take(',')) {
                    const double next = sum();
                    best = name == u"max" ? std::max(best, next) : std::min(best, next);
                }
                return take(')') ? best : fail();
            }
            if (!take(')')) {
                return fail();
            }
            if (name == u"sin") { return std::sin(x * kRadPerDeg); }
            if (name == u"cos") { return std::cos(x * kRadPerDeg); }
            if (name == u"tan") { return std::tan(x * kRadPerDeg); }
            if (name == u"atn" || name == u"atan") { return std::atan(x) / kRadPerDeg; }
            if (name == u"sqr" || name == u"sqrt") { return std::sqrt(x); }
            if (name == u"exp") { return std::exp(x); }
            if (name == u"log") { return std::log(x); }
            if (name == u"log10") { return std::log10(x); }
            if (name == u"abs") { return std::abs(x); }
            if (name == u"int") { return std::floor(x); }
            return fail();
        }
        const auto found = m_names.constFind(name);
        return found == m_names.constEnd() ? fail() : *found;
    }

    QString m_text;
    const Names& m_names;
    qsizetype m_at{0};
    int m_depth{0};
    bool m_bad{false};
};

// Splits at commas, and at spaces if asked to, but not within parentheses.
QStringList splitOutside(const QString& text, bool atSpaces)
{
    QStringList parts;
    QString part;
    int depth = 0;
    for (const QChar c : text) {
        depth += c == QLatin1Char('(') ? 1 : c == QLatin1Char(')') ? -1 : 0;
        if (depth <= 0 && (c == QLatin1Char(',') || (atSpaces && c.isSpace()))) {
            if (!part.isEmpty()) {
                parts.append(part);
                part.clear();
            }
        } else {
            part += c;
        }
    }
    if (!part.isEmpty()) {
        parts.append(part);
    }
    return parts;
}

// "a=1, b=a*2": false if any of it cannot be read.
bool setNames(const QString& text, Names& names)
{
    const QStringList parts = splitOutside(text, false);
    for (const QString& part : parts) {
        const qsizetype equals = part.indexOf(QLatin1Char('='));
        const QString name = part.left(equals).trimmed().toLower();
        if (part.trimmed().isEmpty()) {
            continue;
        }
        if (equals < 1 || name.isEmpty()) {
            return false;
        }
        const std::optional<double> value = Formula(part.mid(equals + 1), names).value();
        if (!value) {
            return false;
        }
        names.insert(name, *value);
    }
    return true;
}

// The segment this far along the wire with that tag, as in 4nec2's "50%".
std::optional<int> segmentAt(double percent, int tag, const std::vector<NecCard>& wires)
{
    const auto wire = std::ranges::find_if(
        wires, [tag](const NecCard& card) { return card.name == "GW" && card.whole[0] == tag; });
    if (wire == wires.end() || wire->whole[1] < 1 || !(percent >= 0.0 && percent <= 100.0)) {
        return std::nullopt;
    }
    return std::clamp(static_cast<int>(std::ceil(percent / 100.0 * wire->whole[1])), 1,
                      wire->whole[1]);
}

std::optional<NecCard> readCard(const QString& name, const QString& rest, int wholes,
                                const Names& names, const std::vector<NecCard>& wires)
{
    const QStringList fields = splitOutside(rest, true);
    NecCard card;
    card.name = name.toStdString();
    for (qsizetype i = 0; i < fields.size(); ++i) {
        const auto index = static_cast<std::size_t>(i);
        const auto first = static_cast<std::size_t>(wholes);
        if (index >= first + card.real.size()) {
            break;
        }
        const bool isPercent = fields[i].endsWith(QLatin1Char('%')) && index > 0 && index < first;
        const std::optional<double> value
            = Formula(isPercent ? fields[i].chopped(1) : fields[i], names).value();
        if (!value) {
            return std::nullopt;
        }
        if (isPercent) {
            const std::optional<int> segment = segmentAt(*value, card.whole[index - 1], wires);
            if (!segment) {
                return std::nullopt;
            }
            card.whole[index] = *segment;
        } else if (index >= first) {
            card.real[index - first] = *value;
        } else if (std::abs(*value) < 1e9) {
            card.whole[index] = static_cast<int>(std::lround(*value));
        } else {
            return std::nullopt;
        }
    }
    return card;
}

template <std::size_t Size>
bool isOneOf(const QString& name, const std::array<QLatin1StringView, Size>& names)
{
    return std::ranges::find(names, name) != names.end();
}

} // namespace

AntennaFileResult parseAntennaFile(const QByteArray& data)
{
    using namespace Qt::StringLiterals;
    static constexpr std::array kGeometry{"GW"_L1, "GC"_L1, "GA"_L1, "GH"_L1, "GM"_L1, "GR"_L1,
                                          "GS"_L1, "GX"_L1};
    static constexpr std::array kProgram{"EX"_L1, "LD"_L1, "TL"_L1, "NT"_L1, "EK"_L1};
    static constexpr std::array kLeftOut{"CM"_L1, "CE"_L1, "FR"_L1, "GN"_L1, "GD"_L1, "RP"_L1,
                                         "XQ"_L1, "NE"_L1, "NH"_L1, "PT"_L1, "PQ"_L1, "CP"_L1,
                                         "PL"_L1, "KH"_L1, "NX"_L1, "WG"_L1, "MP"_L1, "GE"_L1, "Z0"_L1};
    AntennaFileResult result;
    const auto fail = [&result](AntennaFileError error, int line = 0, const QString& card = {}) {
        result.model = {};
        result.error = error;
        result.line = line;
        result.card = card;
        return result;
    };
    if (data.size() > kAntennaFileMaxBytes) {
        return fail(AntennaFileError::TooLarge);
    }

    Names names = constants();
    int sources = 0;
    bool hasRun = false;
    int currentSourceLine = 0;
    int number = 0;
    QString text = QString::fromUtf8(data);
    text.replace("\r\n"_L1, "\n"_L1).replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString& whole : lines) {
        ++number;
        // 4nec2 writes remarks behind an apostrophe.
        const QString line = whole.section(QLatin1Char('\''), 0, 0).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        const QString name = line.left(2).toUpper();
        const QString rest = line.mid(2);
        if (name == "EN"_L1) {
            break;
        }
        // Another feed after a run is for the next run. Loads and lines count even
        // so, as xnec2c writes its cards in any order.
        hasRun |= sources > 0 && (name == "RP"_L1 || name == "XQ"_L1);
        if (hasRun && name == "EX"_L1) {
            break;
        }
        if (isOneOf(name, kLeftOut)) {
            if (name == "GE"_L1 || name == "GN"_L1) {
                const std::optional<NecCard> card = readCard(name, rest, 1, names, {});
                const int ground = card ? card->whole[0] : 0;
                result.overGround |= name == "GE"_L1 ? ground != 0 : ground >= 0;
            }
            continue;
        }
        if (name == "SY"_L1) {
            if (!setNames(rest, names)) {
                return fail(AntennaFileError::BadLine, number);
            }
            continue;
        }
        const bool geometry = isOneOf(name, kGeometry);
        if (!geometry && !isOneOf(name, kProgram)) {
            return name.size() == 2 && name[0].isLetter() && name[1].isLetter()
                ? fail(AntennaFileError::Unsupported, number, name)
                : fail(AntennaFileError::BadLine, number);
        }
        std::optional<NecCard> card = readCard(name, rest, geometry ? 2 : 4, names,
                                               result.model.geometry);
        if (!card) {
            return fail(AntennaFileError::BadLine, number);
        }
        card->line = number;
        if (name == "EX"_L1) {
            // 0 and 5 set a voltage, and 4nec2's 6 a current. For the pattern of
            // an antenna with one feed they are the same.
            const int kind = card->whole[0];
            if (kind != 0 && kind != 5 && kind != 6) {
                return fail(AntennaFileError::Unsupported, number, u"EX %1"_s.arg(kind));
            }
            currentSourceLine = kind == 6 ? number : currentSourceLine;
            ++sources;
            card->whole[0] = 0;
            if (card->real[0] == 0.0 && card->real[1] == 0.0) {
                card->real[0] = 1.0;
            }
        }
        if (name == "LD"_L1 && (card->whole[0] < 0 || card->whole[0] > 5)) {
            return fail(AntennaFileError::Unsupported, number, u"LD %1"_s.arg(card->whole[0]));
        }
        (geometry ? result.model.geometry : result.model.program).push_back(std::move(*card));
    }
    if (result.model.geometry.empty()) {
        return fail(AntennaFileError::NoWires);
    }
    if (sources == 0) {
        return fail(AntennaFileError::NoSource);
    }
    if (sources > 1 && currentSourceLine > 0) {
        return fail(AntennaFileError::SourceKind, currentSourceLine);
    }
    return result;
}

AntennaFileResult openAntennaFile(const QByteArray& data, double frequencyMhz,
                                  const TerrainGround& ground, double heightFt,
                                  double turnedDegrees, const std::atomic<bool>* cancelled)
{
    constexpr double kFeetPerMeter = 1.0 / 0.3048;
    constexpr double kLightFtMhz = 983.5712;
    AntennaFileResult result = parseAntennaFile(data);
    if (result.error != AntennaFileError::None) {
        return result;
    }
    const auto fail = [&result](AntennaFileError error, int line) {
        result.model = {};
        result.error = error;
        result.line = line;
        return result;
    };
    const WireCheck check = checkWires(result.model);
    switch (check.problem) {
    case WireProblem::None: break;
    case WireProblem::BadWire: return fail(AntennaFileError::BadWire, check.line);
    case WireProblem::TooManySegments: return fail(AntennaFileError::TooManySegments, check.line);
    case WireProblem::NoSuchSegment: return fail(AntennaFileError::NoSuchSegment, check.line);
    case WireProblem::WiresCross: return fail(AntennaFileError::WiresCross, check.line);
    case WireProblem::Unsolvable: return fail(AntennaFileError::Unsolvable, check.line);
    }
    result.lowestFt = check.lowestMeters * kFeetPerMeter;
    result.longestSegmentFt = check.longestSegmentMeters * kFeetPerMeter;
    if (result.overGround && result.lowestFt <= 0.0) {
        return fail(AntennaFileError::TouchesGround, check.lowestLine);
    }
    if (check.highestMeters * kFeetPerMeter > kTerrainMaxElementFt) {
        return fail(AntennaFileError::TooHigh, check.highestLine);
    }
    if (result.lowestFt < -kTerrainMaxElementFt) {
        return fail(AntennaFileError::TooHigh, check.lowestLine);
    }

    if (result.longestSegmentFt >= kLongestWireSegment * kLightFtMhz / frequencyMhz) {
        frequencyMhz = std::clamp(0.1 * kLightFtMhz / result.longestSegmentFt, 1.8, 54.0);
    }
    if (result.overGround) {
        heightFt = 0.0;
    } else if (result.lowestFt + heightFt <= 0.0) {
        heightFt = 50.0 - result.lowestFt;
    }
    if (!solveWires(result.model, frequencyMhz, ground, {{heightFt, false}}, turnedDegrees, cancelled)) {
        return fail(AntennaFileError::Unsolvable, 0);
    }
    return result;
}

} // namespace AetherSDR
