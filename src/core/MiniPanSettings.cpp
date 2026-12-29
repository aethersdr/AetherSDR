#include "core/MiniPanSettings.h"

#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QString>

#include <algorithm>

namespace AetherSDR {

namespace {
const QString kMiniPanKey = QStringLiteral("MiniPan");
const QString kSpanField  = QStringLiteral("spanKHz");
const QString kDisplayField = QStringLiteral("display");
const QString kWindowField = QStringLiteral("settingsWindow");

int clampedInt(const QJsonObject& o, const char* key, int lo, int hi, int fallback)
{
    return std::clamp(o.value(QLatin1String(key)).toInt(fallback), lo, hi);
}

QColor storedColor(const QJsonObject& o, const char* key)
{
    const QString name = o.value(QLatin1String(key)).toString();
    return name.isEmpty() ? QColor() : QColor(name);   // unparseable is invalid too
}
} // namespace

QJsonObject MiniPanSettings::readObj()
{
    const QString json =
        AppSettings::instance().value(kMiniPanKey, QString{}).toString();
    if (json.isEmpty())
        return {};
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

void MiniPanSettings::store(const QJsonObject& o)
{
    AppSettings::instance().setValue(
        kMiniPanKey, QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
}

void MiniPanSettings::write(const QJsonObject& o)
{
    store(o);
    AppSettings::instance().save();
}

QString MiniPanSettings::windowGeometry()
{
    return readObj().value(kWindowField).toString();
}

void MiniPanSettings::setWindowGeometry(const QString& geometry)
{
    QJsonObject o = readObj();
    o.insert(kWindowField, geometry);
    store(o);
}

double MiniPanSettings::spanKHz()
{
    const double v = readObj().value(kSpanField).toDouble(kSpanNarrowKHz);
    // Only the spans the UI offers are legal; a hand-edited or
    // future-version value falls back to the narrow default rather than
    // asking the radio for a span it may refuse.
    return (v == kSpanWideKHz || v == kSpanCloseKHz) ? v : kSpanNarrowKHz;
}

void MiniPanSettings::setSpanKHz(double kHz)
{
    QJsonObject o = readObj();
    o[kSpanField] = (kHz == kSpanWideKHz || kHz == kSpanCloseKHz) ? kHz : kSpanNarrowKHz;
    write(o);
}

bool MiniPanSettings::hasDisplay()
{
    return readObj().value(kDisplayField).isObject();
}

MiniPanSettings::Display MiniPanSettings::display()
{
    const QJsonObject o = readObj().value(kDisplayField).toObject();
    Display d;
    d.heatMap = o.value(QLatin1String("heatMap")).toBool(d.heatMap);
    d.grid = o.value(QLatin1String("grid")).toBool(d.grid);
    d.weightedAverage = o.value(QLatin1String("weightedAverage")).toBool(d.weightedAverage);
    d.average = clampedInt(o, "average", 0, 100, d.average);
    d.fps = clampedInt(o, "fps", 5, 60, d.fps);
    d.smoothPx = clampedInt(o, "smoothPx", 0, 16, d.smoothPx);
    d.decombHz = clampedInt(o, "decombHz", 0, 600, d.decombHz);
    d.lineWidth = static_cast<float>(
        std::clamp(o.value(QLatin1String("lineWidth")).toDouble(d.lineWidth), 0.0, 5.0));
    d.lineColor = storedColor(o, "lineColor");
    d.fillPercent = clampedInt(o, "fillPercent", 0, 100, d.fillPercent);
    d.fillColor = storedColor(o, "fillColor");
    d.peakColor = storedColor(o, "peakColor");
    d.floorAuto = o.value(QLatin1String("floorAuto")).toBool(d.floorAuto);
    d.floorPosition = clampedInt(o, "floorPosition", 1, 99, d.floorPosition);
    d.scaleMaxFixed = o.value(QLatin1String("scaleMaxFixed")).toBool(d.scaleMaxFixed);
    d.scaleMaxDbm = clampedInt(o, "scaleMaxDbm", kScaleMaxLowDbm, kScaleMaxHighDbm, d.scaleMaxDbm);
    d.peakHold = o.value(QLatin1String("peakHold")).toBool(d.peakHold);
    d.peakDecayDbPerSec = clampedInt(o, "peakDecayDbPerSec", 0, 60, d.peakDecayDbPerSec);
    return d;
}

void MiniPanSettings::setDisplay(const Display& d)
{
    QJsonObject o{
        {QStringLiteral("heatMap"), d.heatMap},
        {QStringLiteral("grid"), d.grid},
        {QStringLiteral("weightedAverage"), d.weightedAverage},
        {QStringLiteral("average"), d.average},
        {QStringLiteral("fps"), d.fps},
        {QStringLiteral("smoothPx"), d.smoothPx},
        {QStringLiteral("decombHz"), d.decombHz},
        {QStringLiteral("lineWidth"), d.lineWidth},
        {QStringLiteral("fillPercent"), d.fillPercent},
        {QStringLiteral("floorAuto"), d.floorAuto},
        {QStringLiteral("floorPosition"), d.floorPosition},
        {QStringLiteral("scaleMaxFixed"), d.scaleMaxFixed},
        {QStringLiteral("scaleMaxDbm"), d.scaleMaxDbm},
        {QStringLiteral("peakHold"), d.peakHold},
        {QStringLiteral("peakDecayDbPerSec"), d.peakDecayDbPerSec},
    };
    if (d.lineColor.isValid()) {
        o.insert(QStringLiteral("lineColor"), d.lineColor.name());
    }
    if (d.peakColor.isValid()) {
        o.insert(QStringLiteral("peakColor"), d.peakColor.name());
    }
    if (d.fillColor.isValid()) {
        o.insert(QStringLiteral("fillColor"), d.fillColor.name());
    }
    QJsonObject root = readObj();
    root.insert(kDisplayField, o);
    write(root);
}

} // namespace AetherSDR
