#include "PlasmaSvgSanitizer.h"

#include <QBuffer>
#include <QHash>
#include <QImageReader>
#include <QRegularExpression>
#include <QSet>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <cmath>
#include <vector>

namespace AetherSDR {
namespace {

constexpr int kMaxDepth = 64;
constexpr int kMaxElements = 50'000;
constexpr int kMaxReferenceDepth = 200;
// Elements drawn once every reference is followed. A few nested <use> elements
// can ask for billions.
constexpr qint64 kMaxDrawnElements = 200'000;
constexpr double kMaxDimension = 16'384.0;
constexpr int kMaxImageSide = 4'096;
constexpr int kMaxEntityExpansion = 4'096;

struct Node {
    std::vector<int> children;
    QStringList references;
    qint64 cost{-1};
    bool visiting{false};
};

QString localName(QStringView qualified)
{
    const qsizetype colon = qualified.lastIndexOf(QLatin1Char(':'));
    return qualified.mid(colon + 1).toString();
}

bool isAllowedElement(const QString& name)
{
    static const QSet<QString> allowed{
        QStringLiteral("svg"), QStringLiteral("g"), QStringLiteral("defs"),
        QStringLiteral("symbol"), QStringLiteral("use"), QStringLiteral("switch"),
        QStringLiteral("path"), QStringLiteral("rect"), QStringLiteral("circle"),
        QStringLiteral("ellipse"), QStringLiteral("line"),
        QStringLiteral("polyline"), QStringLiteral("polygon"),
        QStringLiteral("text"), QStringLiteral("tspan"),
        QStringLiteral("linearGradient"), QStringLiteral("radialGradient"),
        QStringLiteral("stop"), QStringLiteral("solidColor"),
        QStringLiteral("mask"), QStringLiteral("clipPath"),
        QStringLiteral("style"), QStringLiteral("image"),
    };
    return allowed.contains(name);
}

// Every url(...) must point inside the document. A backslash can spell "url"
// in a way this check wouldn't see, and no real theme needs one.
bool isSafeCss(const QString& css)
{
    if (css.contains(QLatin1Char('\\'))
        || css.contains(QLatin1String("@import"), Qt::CaseInsensitive)) {
        return false;
    }
    static const QRegularExpression url(
        QStringLiteral("url\\s*\\(\\s*[\"']?\\s*(.)"),
        QRegularExpression::CaseInsensitiveOption
            | QRegularExpression::DotMatchesEverythingOption);
    qsizetype checked = 0;
    for (auto it = url.globalMatch(css); it.hasNext(); ++checked) {
        if (it.next().captured(1) != QLatin1String("#")) {
            return false;
        }
    }
    // A "url" the pattern did not understand is not assumed to be harmless.
    return css.count(QLatin1String("url"), Qt::CaseInsensitive) == checked;
}

void collectCssReferences(const QString& css, QStringList& into)
{
    static const QRegularExpression ref(
        QStringLiteral("url\\s*\\(\\s*[\"']?\\s*#([^\"')\\s]+)"),
        QRegularExpression::CaseInsensitiveOption);
    for (auto it = ref.globalMatch(css); it.hasNext();) {
        into.append(it.next().captured(1));
    }
}

// The declared type proves nothing: Qt picks a decoder from the bytes, so SVG
// labelled as PNG would be parsed as SVG, unchecked.
bool isSafeEmbeddedImage(const QString& href)
{
    static const QRegularExpression dataUri(
        QStringLiteral("^\\s*data:image/(?:png|jpe?g);base64,(.*)$"),
        QRegularExpression::CaseInsensitiveOption
            | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch match = dataUri.match(href);
    if (!match.hasMatch()) {
        return false;
    }
    QByteArray bytes = QByteArray::fromBase64(match.captured(1).toLatin1());
    QByteArray format;
    if (bytes.startsWith("\x89PNG\r\n\x1a\n")) {
        format = "png";
    } else if (bytes.startsWith("\xff\xd8\xff")) {
        format = "jpeg";
    } else {
        return false;
    }
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, format);
    reader.setDecideFormatFromContent(false);
    const QSize size = reader.size();
    return size.isValid() && size.width() <= kMaxImageSide
        && size.height() <= kMaxImageSide;
}

bool isSaneDimension(const QString& text)
{
    static const QRegularExpression number(
        QStringLiteral("^\\s*([-+]?[0-9.]+(?:[eE][-+]?[0-9]+)?)"));
    const QRegularExpressionMatch match = number.match(text);
    if (!match.hasMatch()) {
        return true;   // Qt ignores a size it can't read.
    }
    const double value = match.captured(1).toDouble();
    return std::isfinite(value) && std::abs(value) <= kMaxDimension;
}

bool isSaneViewBox(const QString& text)
{
    static const QRegularExpression separator(QStringLiteral("[\\s,]+"));
    const QStringList parts = text.split(separator, Qt::SkipEmptyParts);
    return std::all_of(parts.begin(), parts.end(), isSaneDimension);
}

// How many elements drawing `index` visits, or -1 when a reference loops or
// the total passes the limit.
qint64 drawnElements(std::vector<Node>& nodes, const QHash<QString, int>& ids,
                     int index, int depth)
{
    Node& node = nodes[static_cast<size_t>(index)];
    if (node.cost >= 0) {
        return node.cost;
    }
    if (node.visiting || depth > kMaxReferenceDepth) {
        return -1;
    }
    node.visiting = true;
    qint64 total = 1;
    const auto add = [&](int other) {
        const qint64 cost = drawnElements(nodes, ids, other, depth + 1);
        total = cost < 0 ? -1 : total + cost;
        return total >= 0 && total <= kMaxDrawnElements;
    };
    for (const int child : node.children) {
        if (!add(child)) {
            return -1;
        }
    }
    for (const QString& id : node.references) {
        const auto target = ids.constFind(id);
        if (target != ids.constEnd() && !add(target.value())) {
            return -1;
        }
    }
    node.visiting = false;
    node.cost = total;
    return total;
}

} // namespace

QByteArray sanitizePlasmaSvg(const QByteArray& svg, QString* error)
{
    const auto fail = [error](const QString& reason) {
        if (error) {
            *error = reason;
        }
        return QByteArray();
    };

    QXmlStreamReader in(svg);
    // Names stay as written ("xlink:href"). Artwork often uses editor prefixes
    // without declaring them, which is an error only with namespaces on.
    in.setNamespaceProcessing(false);
    in.setEntityExpansionLimit(kMaxEntityExpansion);

    QByteArray result;
    QXmlStreamWriter out(&result);
    std::vector<Node> nodes;
    std::vector<int> open;
    QHash<QString, int> ids;

    while (!in.atEnd()) {
        switch (in.readNext()) {
        case QXmlStreamReader::StartElement: {
            const QString name = localName(in.qualifiedName());
            if (open.empty() && name != QLatin1String("svg")) {
                return fail(QStringLiteral("it is not an SVG image"));
            }
            if (open.size() >= static_cast<size_t>(kMaxDepth)) {
                return fail(QStringLiteral("its elements are nested too deeply"));
            }
            if (nodes.size() >= static_cast<size_t>(kMaxElements)) {
                return fail(QStringLiteral("it has too many elements"));
            }
            if (!isAllowedElement(name)) {
                in.skipCurrentElement();
                break;
            }

            const QXmlStreamAttributes attributes = in.attributes();
            QXmlStreamAttributes kept;
            Node node;
            QString id;
            bool hasImage = false;
            for (const QXmlStreamAttribute& attribute : attributes) {
                const QString qualified = attribute.qualifiedName().toString();
                const QString key = localName(qualified);
                const QString value = attribute.value().toString();
                if (key.startsWith(QLatin1String("on"), Qt::CaseInsensitive)
                    || qualified == QLatin1String("xml:base")
                    || key == QLatin1String("src")
                    || key == QLatin1String("filter")) {
                    continue;
                }
                if (key.compare(QLatin1String("href"), Qt::CaseInsensitive) == 0) {
                    if (name == QLatin1String("image")) {
                        if (!isSafeEmbeddedImage(value)) {
                            continue;
                        }
                        hasImage = true;
                    } else if (value.startsWith(QLatin1Char('#'))) {
                        node.references.append(value.mid(1));
                    } else {
                        continue;
                    }
                } else if (!isSafeCss(value)) {
                    continue;
                } else {
                    collectCssReferences(value, node.references);
                }
                if (key == QLatin1String("id")) {
                    id = value;
                }
                if (name == QLatin1String("svg")
                    && ((key == QLatin1String("viewBox") && !isSaneViewBox(value))
                        || ((key == QLatin1String("width")
                             || key == QLatin1String("height"))
                            && !isSaneDimension(value)))) {
                    return fail(QStringLiteral("its dimensions are too large"));
                }
                kept.append(qualified, value);
            }
            if (name == QLatin1String("image") && !hasImage) {
                in.skipCurrentElement();
                break;
            }

            const int index = static_cast<int>(nodes.size());
            if (!open.empty()) {
                nodes[static_cast<size_t>(open.back())].children.push_back(index);
            }
            if (!id.isEmpty() && !ids.contains(id)) {
                ids.insert(id, index);
            }
            nodes.push_back(std::move(node));

            if (name == QLatin1String("style")) {
                const QString css =
                    in.readElementText(QXmlStreamReader::SkipChildElements);
                out.writeStartElement(in.qualifiedName().toString());
                out.writeAttributes(kept);
                out.writeCharacters(isSafeCss(css) ? css : QString());
                out.writeEndElement();
                break;
            }
            out.writeStartElement(in.qualifiedName().toString());
            out.writeAttributes(kept);
            open.push_back(index);
            break;
        }
        case QXmlStreamReader::EndElement:
            out.writeEndElement();
            open.pop_back();
            break;
        case QXmlStreamReader::Characters:
            if (!open.empty() && !in.isWhitespace()) {
                out.writeCharacters(in.text().toString());
            }
            break;
        default:
            break;   // DOCTYPE, comments and processing instructions
        }
    }
    if (in.hasError()) {
        return fail(QStringLiteral("it is damaged: %1").arg(in.errorString()));
    }
    if (nodes.empty()) {
        return fail(QStringLiteral("it is empty"));
    }
    if (drawnElements(nodes, ids, 0, 0) < 0) {
        return fail(QStringLiteral("it would take too long to draw"));
    }
    return result;
}

} // namespace AetherSDR
