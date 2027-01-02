#include "GroundContrast.h"

#include "core/ColorContrast.h"

#include <QImage>
#include <QPixmap>

#include <algorithm>
#include <array>
#include <optional>
#include <vector>

namespace AetherSDR {
namespace {

// relativeLuminance() for 8-bit channels, fast enough for each pixel of a window.
double luminance(int r, int g, int b)
{
    static const auto tables = [] {
        std::array<std::array<double, 256>, 3> made{};
        for (int v = 0; v < 256; ++v) {
            made[0][v] = relativeLuminance(QColor(v, 0, 0));
            made[1][v] = relativeLuminance(QColor(0, v, 0));
            made[2][v] = relativeLuminance(QColor(0, 0, v));
        }
        return made;
    }();
    return tables[0][r] + tables[1][g] + tables[2][b];
}

QRgb over(QRgb under, QRgb c)
{
    const int a = qAlpha(c);
    const auto channel = [a](int below, int above) {
        return (below * (255 - a) + above * a + 127) / 255;
    };
    return qRgb(channel(qRed(under), qRed(c)), channel(qGreen(under), qGreen(c)),
                channel(qBlue(under), qBlue(c)));
}

std::vector<QRgb> rgbOf(const QList<QColor>& colors)
{
    std::vector<QRgb> result;
    for (const QColor& color : colors) {
        result.push_back(color.rgb());
    }
    return result;
}

QRect inner(const QImage& image, const QMargins& margins)
{
    return image.rect().marginsRemoved(
        (QMarginsF(margins) * image.devicePixelRatio()).toMargins());
}

} // namespace

void keepReadable(QPixmap* ground, const QMargins& margins, const QList<QColor>& behind,
                  const QColor& window, const QList<QColor>& inks, double floor)
{
    // A ground between these two is too close to the ink.
    struct Range {
        double from;
        double to;
    };
    std::vector<Range> tooClose;
    for (const QColor& ink : inks) {
        const double light = relativeLuminance(ink) + 0.05;
        tooClose.push_back({light / floor - 0.05, light * floor - 0.05});
    }
    const std::vector<QRgb> under = rgbOf(behind);
    const auto isReadable = [&](QRgb c) {
        return std::all_of(under.begin(), under.end(), [&](QRgb below) {
            const QRgb seen = over(below, c);
            const double light = luminance(qRed(seen), qGreen(seen), qBlue(seen));
            return std::none_of(tooClose.begin(), tooClose.end(), [light](const Range& range) {
                return light > range.from && light < range.to;
            });
        });
    };
    const auto covered = [&](QRgb c) {
        for (int percent = 5; percent < 100; percent += 5) {
            const double share = percent / 100.0;
            const double own = (1.0 - share) * qAlpha(c) / 255.0;
            const auto channel = [&](int cover, int drawn) {
                return qRound((cover * share + drawn * own) / (share + own));
            };
            const QRgb tried = qRgba(channel(window.red(), qRed(c)),
                                     channel(window.green(), qGreen(c)),
                                     channel(window.blue(), qBlue(c)),
                                     qRound((share + own) * 255.0));
            if (isReadable(tried)) {
                return tried;
            }
        }
        return window.rgb();
    };

    QImage image = ground->toImage().convertToFormat(QImage::Format_ARGB32);
    const QRect area = inner(image, margins);
    // Artwork repeats its colors: each is worked out once, or nearly so.
    struct Known {
        QRgb color;
        QRgb result;
    };
    std::vector<std::optional<Known>> known(1U << 14U);
    bool changed = false;
    for (int y = area.top(); y <= area.bottom(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = area.left(); x <= area.right(); ++x) {
            const QRgb c = line[x];
            std::optional<Known>& slot = known[(c * 2654435761U) >> 18U];
            if (!slot || slot->color != c) {
                slot = Known{c, isReadable(c) ? c : covered(c)};
            }
            if (slot->result != c) {
                line[x] = slot->result;
                changed = true;
            }
        }
    }
    if (changed) {
        *ground = QPixmap::fromImage(image);
    }
}

QList<QColor> seenColors(const QPixmap& ground, const QMargins& margins,
                         const QList<QColor>& behind)
{
    const QImage image = ground.toImage().convertToFormat(QImage::Format_ARGB32);
    const QRect area = inner(image, margins);
    const std::vector<QRgb> under = rgbOf(behind);
    double least = 2.0;
    double most = -1.0;
    QRgb darkest = 0;
    QRgb lightest = 0;
    std::optional<QRgb> last;
    for (int y = area.top(); y <= area.bottom(); ++y) {
        const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = area.left(); x <= area.right(); ++x) {
            if (last == line[x]) {
                continue;
            }
            last = line[x];
            for (const QRgb below : under) {
                const QRgb seen = over(below, line[x]);
                const double light = luminance(qRed(seen), qGreen(seen), qBlue(seen));
                if (light < least) {
                    least = light;
                    darkest = seen;
                }
                if (light > most) {
                    most = light;
                    lightest = seen;
                }
            }
        }
    }
    return last ? QList<QColor>{QColor(darkest), QColor(lightest)} : QList<QColor>();
}

} // namespace AetherSDR
