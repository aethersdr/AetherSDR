#include "VfoDisplayDefaults.h"

#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

namespace AetherSDR {
namespace VfoDisplayDefaults {
namespace {

constexpr auto kRootKey       = "VfoDisplayDefaults";
constexpr auto kMarkerWidth   = "markerWidth";
constexpr auto kFilterEdges   = "filterEdgesHidden";
constexpr auto kFrequencySize = "frequencySize";
constexpr auto kFlagStyle     = "flagStyle";

// 3 px is the historical default: before this document existed, a slice with no
// stored width fell out of the MarkerThin migration as "not thin" → 3. Keeping
// it means an existing operator sees no change on a profile they never touched.
constexpr int kDefaultMarkerWidth = 3;

QJsonObject load()
{
    const QByteArray stored = AppSettings::instance()
        .value(QString::fromLatin1(kRootKey), QStringLiteral("{}"))
        .toString().toUtf8();
    const QJsonDocument doc = QJsonDocument::fromJson(stored);
    return doc.isObject() ? doc.object() : QJsonObject{};
}

// Read-modify-write the whole document so one property never clobbers the
// other: the object is the unit of ownership (Principle V).
void store(const QJsonObject& object)
{
    auto& settings = AppSettings::instance();
    settings.setValue(
        QString::fromLatin1(kRootKey),
        QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    settings.save();
}

} // namespace

int normalizeMarkerWidth(int widthPx)
{
    if (widthPx <= 0) return 0;
    if (widthPx <= 1) return 1;
    return 3;
}

int markerWidth()
{
    return normalizeMarkerWidth(
        load().value(QString::fromLatin1(kMarkerWidth)).toInt(kDefaultMarkerWidth));
}

bool filterEdgesHidden()
{
    return load().value(QString::fromLatin1(kFilterEdges)).toBool(false);
}

FrequencySize frequencySize(FrequencySize unset)
{
    const QString stored =
        load().value(QString::fromLatin1(kFrequencySize)).toString();
    if (stored == QLatin1String("large")) {
        return FrequencySize::Large;
    }
    if (stored == QLatin1String("medium")) {
        return FrequencySize::Medium;
    }
    return stored.isEmpty() ? unset : FrequencySize::Small;
}

double frequencyScale(FrequencySize size)
{
    switch (size) {
    case FrequencySize::Large:
        return 1.5;
    case FrequencySize::Medium:
        return 1.25;
    case FrequencySize::Small:
        break;
    }
    return 1.0;
}

void setMarkerWidth(int widthPx)
{
    QJsonObject object = load();
    object.insert(QString::fromLatin1(kMarkerWidth), normalizeMarkerWidth(widthPx));
    store(object);
}

void setFilterEdgesHidden(bool hide)
{
    QJsonObject object = load();
    object.insert(QString::fromLatin1(kFilterEdges), hide);
    store(object);
}

void setFrequencySize(FrequencySize size)
{
    QJsonObject object = load();
    object.insert(QString::fromLatin1(kFrequencySize),
                  size == FrequencySize::Large    ? QStringLiteral("large")
                  : size == FrequencySize::Medium ? QStringLiteral("medium")
                                                  : QStringLiteral("small"));
    store(object);
}

FlagStyle flagStyle()
{
    const QString stored =
        load().value(QString::fromLatin1(kFlagStyle)).toString();
    if (stored == QLatin1String("clear-obsidian")) {
        return FlagStyle::ClearObsidian;
    }
    if (stored == QLatin1String("frosted-obsidian")) {
        return FlagStyle::FrostedObsidian;
    }
    if (stored == QLatin1String("anchored-edge")) {
        return FlagStyle::AnchoredEdgeGlass;
    }
    if (stored == QLatin1String("adaptive-frost")) {
        return FlagStyle::AdaptiveFrost;
    }
    return FlagStyle::ChromePrism;
}

void setFlagStyle(FlagStyle style)
{
    QJsonObject object = load();
    QString id = QStringLiteral("chrome-prism");
    switch (style) {
    case FlagStyle::ChromePrism:
        id = QStringLiteral("chrome-prism");
        break;
    case FlagStyle::ClearObsidian:
        id = QStringLiteral("clear-obsidian");
        break;
    case FlagStyle::FrostedObsidian:
        id = QStringLiteral("frosted-obsidian");
        break;
    case FlagStyle::AnchoredEdgeGlass:
        id = QStringLiteral("anchored-edge");
        break;
    case FlagStyle::AdaptiveFrost:
        id = QStringLiteral("adaptive-frost");
        break;
    }
    object.insert(QString::fromLatin1(kFlagStyle), id);
    store(object);
}

} // namespace VfoDisplayDefaults
} // namespace AetherSDR
