// A theme downloaded from the KDE store is untrusted (RFC #8394). It must not
// read the user's files or open a network path, leave its folder, or exhaust
// memory, and it must never set a transmit, warning or error color.

#include "core/ColorContrast.h"
#include "core/KdeThemeDocument.h"
#include "core/PlasmaSvgSanitizer.h"
#include "core/PlasmaThemePackage.h"

#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace AetherSDR;

namespace {

const QByteArray kColors = "[Colors:Window]\nBackgroundNormal=44,55,70\n"
                           "ForegroundNormal=239,240,241\n";
const QByteArray kSvg = "<svg><rect id=\"center\" width=\"4\" height=\"4\"/></svg>";

struct Entry {
    QByteArray name;
    QByteArray data;
    char type{'0'};
    QByteArray link;
};

QByteArray tar(const QList<Entry>& entries)
{
    QByteArray out;
    for (const Entry& entry : entries) {
        QByteArray header(512, '\0');
        const auto put = [&header](int at, const QByteArray& text) {
            header.replace(at, text.size(), text);
        };
        put(0, entry.name);
        put(100, "0000644");
        put(108, "0000000");
        put(116, "0000000");
        put(124, QByteArray::number(entry.data.size(), 8).rightJustified(11, '0'));
        put(136, "00000000000");
        put(148, QByteArray(8, ' '));
        header[156] = entry.type;
        put(157, entry.link);
        put(257, QByteArray("ustar\0" "00", 8));
        uint sum = 0;
        for (const char c : header) {
            sum += static_cast<uchar>(c);
        }
        put(148, QByteArray::number(sum, 8).rightJustified(6, '0') + QByteArray("\0 ", 2));
        out += header + entry.data;
        out += QByteArray((512 - entry.data.size() % 512) % 512, '\0');
    }
    return out + QByteArray(1024, '\0');
}

QString embedded(const QByteArray& bytes, const char* type)
{
    return QStringLiteral("<svg><image id=\"i\" xlink:href=\"data:%1;base64,%2\"/></svg>")
        .arg(QLatin1String(type), QString::fromLatin1(bytes.toBase64()));
}

} // namespace

class PlasmaThemePackageTest : public QObject {
    Q_OBJECT

private:
    std::optional<PlasmaThemePackage> load(const QByteArray& data, QString* error,
                                           const PlasmaThemeLimits& limits = {})
    {
        QFile file(m_dir.filePath(QStringLiteral("theme.tar")));
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) {
            return std::nullopt;
        }
        file.close();
        return PlasmaThemePackage::load(file.fileName(), error, limits);
    }

    QTemporaryDir m_dir;

private slots:
    void svgKeepsNothingThatPointsOutsideIt()
    {
        const QList<QByteArray> hostile{
            "<image id=\"x\" xlink:href=\"/etc/passwd\"/>",
            "<image id=\"x\" href=\"file:///etc/passwd\"/>",
            "<image id=\"x\" href=\"\\\\evil\\share\\a.png\"/>",
            "<image id=\"x\" href=\"//evil/share/a.png\"/>",
            "<use id=\"x\" xlink:href=\"/etc/passwd\"/>",
            "<rect id=\"x\" style=\"fill:url(/etc/passwd)\"/>",
            "<rect id=\"x\" style=\"fill:u\\72l(/etc/passwd)\"/>",
            "<style>@import '/etc/passwd';</style>",
            "<font-face-uri xlink:href=\"/etc/passwd\"/>",
            "<foreignObject><a href=\"/etc/passwd\"/></foreignObject>",
            "<script>/etc/passwd</script>",
        };
        for (const QByteArray& body : hostile) {
            QString error;
            const QByteArray clean = sanitizePlasmaSvg(
                "<svg><g id=\"keep\"/>" + body + "</svg>", &error);
            QVERIFY2(clean.contains("keep"), qPrintable(error));
            QVERIFY2(!clean.contains("passwd") && !clean.contains("evil"), body);
        }
        const QByteArray entity = sanitizePlasmaSvg(
            "<!DOCTYPE svg [<!ENTITY p \"/etc/passwd\">]>"
            "<svg><image id=\"x\" href=\"&p;\"/><g id=\"keep\"/></svg>", nullptr);
        QVERIFY(entity.contains("keep"));
        QVERIFY(!entity.contains("passwd"));
    }

    void embeddedImageMustBeWhatItSays()
    {
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        QVERIFY(QImage(2, 2, QImage::Format_ARGB32).save(&buffer, "PNG"));
        QVERIFY(sanitizePlasmaSvg(embedded(png, "image/png").toUtf8(), nullptr)
                    .contains("<image"));
        // SVG under a PNG label: Qt decides by content and would load its links.
        const QByteArray nested = "<svg><image href=\"/etc/passwd\"/></svg>";
        for (const char* type : {"image/png", "image/svg+xml"}) {
            QVERIFY(!sanitizePlasmaSvg(embedded(nested, type).toUtf8(), nullptr)
                         .contains("<image"));
        }
    }

    void svgThatNeverFinishesDrawingIsRefused()
    {
        QByteArray svg = "<svg><defs><g id=\"a0\"><rect/></g>";
        for (int i = 1; i <= 30; ++i) {
            const QByteArray use =
                "<use xlink:href=\"#a" + QByteArray::number(i - 1) + "\"/>";
            svg += "<g id=\"a" + QByteArray::number(i) + "\">" + use + use + "</g>";
        }
        svg += "</defs><use xlink:href=\"#a30\"/></svg>";
        QVERIFY(sanitizePlasmaSvg(svg, nullptr).isEmpty());
        QVERIFY(sanitizePlasmaSvg("<svg><g id=\"a\"><use href=\"#a\"/></g></svg>", nullptr)
                    .isEmpty());
        QVERIFY(sanitizePlasmaSvg("<svg width=\"9999999\"/>", nullptr).isEmpty());
        QVERIFY(sanitizePlasmaSvg("<svg>" + QByteArray("<g>").repeated(100)
                                      + QByteArray("</g>").repeated(100) + "</svg>",
                                  nullptr).isEmpty());
    }

    void archiveCannotLeaveItsFolderOrGrowWithoutLimit()
    {
        const Entry colors{"T/colors", kColors};
        const Entry art{"T/widgets/button.svg", kSvg};
        QString error;
        const auto good = load(tar({colors, art}), &error);
        QVERIFY2(good && good->artwork().contains(QStringLiteral("widgets/button")),
                 qPrintable(error));

        const QList<Entry> hostile{
            {"T/../../evil", "x"},
            {"/etc/evil", "x"},
            {"C:/evil", "x"},
            {"T/widgets/x.svg", {}, '2', "/etc/passwd"},
            {"T/widgets/x.svg", {}, '1', "T/colors"},
        };
        for (const Entry& entry : hostile) {
            error.clear();
            QVERIFY2(!load(tar({colors, art, entry}), &error), entry.name);
            QVERIFY(!error.isEmpty());
        }

        PlasmaThemeLimits small;
        small.maxTotalBytes = 1000;
        // In a file the reader has no use for, so skipping it can't hide it.
        QVERIFY(!load(tar({colors, art, {"T/notes.txt", QByteArray(2000, 'x')}}),
                      &error, small));
        small = {};
        small.maxFiles = 2;
        QVERIFY(!load(tar({colors, art, {"T/a", "x"}}), &error, small));
    }

    void themeNeverSetsStatusOrRadioColors()
    {
        // A scheme whose highlight is our transmit red.
        PlasmaColorScheme scheme;
        QVERIFY(scheme.parse(kColors + "[Colors:Selection]\nBackgroundNormal=200,30,30\n"));
        QFile file(QStringLiteral(THEME_DIR "/default-dark.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject base = QJsonDocument::fromJson(file.readAll()).object();
        const auto values = [](const QJsonObject& document) {
            return document[u"scopes"][u"root"][u"tokens"].toObject();
        };
        const auto at = [](const QJsonObject& tokens, const QString& token) {
            if (tokens.contains(token)) {
                return tokens.value(token);
            }
            QJsonValue value = tokens;
            for (const QString& part : token.split(QLatin1Char('.'))) {
                value = value.toObject().value(part);
            }
            return value;
        };
        const QJsonObject before = values(base);
        const QJsonObject after =
            values(kdeThemeDocument(scheme, base, base, QStringLiteral("T")));
        QVERIFY(at(after, QStringLiteral("color.accent"))
                != at(before, QStringLiteral("color.accent")));
        for (const char* token :
             {"color.slice.a", "color.slice.b", "color.background.tx", "color.border.tx",
              "color.vfoFlag.txGem", "color.spectrum.trace", "color.waterfall.colormap",
              "color.button.danger.background"}) {
            const QString name = QLatin1String(token);
            if (!at(before, name).isUndefined()) {
                QCOMPARE(at(after, name), at(before, name));
            }
        }
        QCOMPARE(at(after, QStringLiteral("color.tx.solidInk")).toString(),
                 QStringLiteral("#ffffff"));
    }

    void everyInkIsReadable()
    {
        // Mid-grey on mid-grey with a highlight that hardly shows.
        PlasmaColorScheme scheme;
        QVERIFY(scheme.parse("[Colors:Window]\nBackgroundNormal=110,110,115\n"
                             "ForegroundNormal=130,130,130\n"
                             "[Colors:Selection]\nBackgroundNormal=120,118,125\n"
                             "ForegroundNormal=125,125,125\n"));
        QFile file(QStringLiteral(THEME_DIR "/default-dark.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject base = QJsonDocument::fromJson(file.readAll()).object();
        const QJsonObject tokens =
            kdeThemeDocument(scheme, base, base, QStringLiteral("T"))[u"scopes"][u"root"][u"tokens"].toObject();
        const auto color = [&tokens](const char* token) {
            return QColor(tokens.value(QLatin1String(token)).toString());
        };
        for (const char* ground : {"color.background.0", "color.background.1",
                                   "color.background.2", "color.tile.well"}) {
            for (const char* ink : {"color.text.primary", "color.text.secondary",
                                    "color.accent", "color.accent.danger"}) {
                QVERIFY2(contrastRatio(color(ink), color(ground)) >= 4.5, ink);
            }
        }
        QVERIFY(contrastRatio(color("color.canon.keyOnInk"), color("color.canon.keyOn")) >= 4.5);
    }
};

QTEST_MAIN(PlasmaThemePackageTest)
#include "plasma_theme_package_test.moc"
