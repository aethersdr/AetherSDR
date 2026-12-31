// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8ToolConfig.h"

#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QJsonArray>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

const QStringList kPalettes = {
    QStringLiteral("default"), QStringLiteral("blue"),      QStringLiteral("fire"),
    QStringLiteral("glacier"), QStringLiteral("grayscale"), QStringLiteral("plasma"),
    QStringLiteral("purple"),
};
const QStringList kMapShows = {QStringLiteral("all"), QStringLiteral("cq")};
const QStringList kLabelKinds = {
    QStringLiteral("all"), QStringLiteral("cqAndMe"), QStringLiteral("meOnly"),
};

constexpr int kMinSpanHz = 500;
constexpr int kMaxEndHz = 3200;   // the spectrogram's top bin

QString normalizedGrid(const QString& raw)
{
    QString g = raw.trimmed().toUpper().left(6);
    if (g.size() == 5) g.chop(1);
    return g.size() < 4 ? QString() : g;
}

int intOr(const QJsonObject& o, const char* key, int fallback)
{
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isDouble() ? int(std::lround(v.toDouble())) : fallback;
}

QString stringOr(const QJsonObject& o, const char* key, const QString& fallback)
{
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isString() ? v.toString() : fallback;
}

bool boolOr(const QJsonObject& o, const char* key, bool fallback)
{
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isBool() ? v.toBool() : fallback;
}

double doubleOr(const QJsonObject& o, const char* key, double fallback)
{
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isDouble() ? v.toDouble() : fallback;
}

qint64 int64Or(const QJsonObject& o, const char* key, qint64 fallback)
{
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isDouble() ? qint64(std::llround(v.toDouble())) : fallback;
}

QDateTime dateTimeOr(const QJsonObject& o, const char* key)
{
    const QString t = o.value(QLatin1String(key)).toString();
    return t.isEmpty() ? QDateTime() : QDateTime::fromString(t, Qt::ISODate).toUTC();
}

QString dateTimeText(const QDateTime& t)
{
    return t.isValid() ? t.toUTC().toString(Qt::ISODate) : QString();
}

QString activeName(const QJsonObject& doc)
{
    const QString a = doc.value(QStringLiteral("active")).toString();
    return a.isEmpty() ? QString::fromLatin1(Ft8ToolConfig::kDefaultSet) : a;
}

} // namespace

// Each color is the WSJT-X background, or its foreground where there is none.
void Ft8ToolConfig::normalize()
{
    station.myCall = station.myCall.trimmed().toUpper();
    station.myGrid = normalizedGrid(station.myGrid);

    station.iaruRegion = std::clamp(station.iaruRegion, 0, 3);

    if (decoder.mode != QLatin1String("FT4")) decoder.mode = QStringLiteral("FT8");
    decoder.depth = std::clamp(decoder.depth, 1, 3);
    decoder.jt9Path = decoder.jt9Path.trimmed();
    {
        Ft8MultithreadSettings& mt = decoder.multithread;
        mt.threads = std::clamp(mt.threads, 0, 12);
        mt.cycles = std::clamp(mt.cycles, 1, 3);
        mt.sensitivity = std::clamp(mt.sensitivity, 1, 3);
        mt.decoderStart = std::clamp(mt.decoderStart, 0, 4);
        mt.rxFreqSensitivity = std::clamp(mt.rxFreqSensitivity, 1, 3);
    }

    display.fontFamily = display.fontFamily.trimmed();
    display.fontPt = display.fontPt == 0 ? 0 : std::clamp(display.fontPt, 6, 48);

    // The working list: WSJT-X's isSane() rows only (a frequency, a region, a start before
    // the end), known modes, trimmed text, no repeated row.
    {
        QList<Ft8FrequencyItem> fixed;
        for (Ft8FrequencyItem i : frequencies.list) {
            i.mode = i.mode.trimmed();
            i.description = i.description.trimmed();
            i.source = i.source.trimmed();
            if (i.start.isValid()) i.start = i.start.toUTC();
            if (i.end.isValid()) i.end = i.end.toUTC();
            const bool sane = i.hz > 0 && i.region >= 0 && i.region <= 3
                && Ft8FrequencyList::modes().contains(i.mode)
                && (!i.start.isValid() || !i.end.isValid() || i.start < i.end);
            if (sane && !fixed.contains(i)) fixed.append(i);
        }
        frequencies.list = fixed;
    }
    saving.saveDir = saving.saveDir.trimmed();
    saving.allTxtDir = saving.allTxtDir.trimmed();

    Waterfall& w = waterfall;
    // endHz must clear startHz by 500 and stay at or below 3200, so the
    // highest start that can satisfy both is 2700.
    w.startHz = std::clamp(int(std::lround(w.startHz / 50.0)) * 50, 0, kMaxEndHz - kMinSpanHz);
    w.endHz = std::clamp(w.endHz, w.startHz + kMinSpanHz, kMaxEndHz);
    w.timeSpanS = std::clamp(int(std::lround(w.timeSpanS / 15.0)) * 15, 60, 600);
    decoder.rxOffsetHz = std::clamp(decoder.rxOffsetHz, w.startHz, w.endHz);
    decoder.rxGainDb = std::clamp(decoder.rxGainDb, Decoder::kMinRxGainDb, Decoder::kMaxRxGainDb);
    if (!kPalettes.contains(w.palette)) w.palette = QStringLiteral("glacier");
    if (w.levelMode != QLatin1String("manual")) w.levelMode = QStringLiteral("auto");
    w.autoOffsetDb = std::clamp(w.autoOffsetDb, 0, 20);
    w.autoRangeDb = std::clamp(w.autoRangeDb, 10, 60);
    w.floorTrackS = std::isfinite(w.floorTrackS) ? std::clamp(w.floorTrackS, 0.5, 30.0) : 3.0;
    w.manualBottomDb = std::clamp(w.manualBottomDb, -160, 0);
    w.manualRangeDb = std::clamp(w.manualRangeDb, 10, 60);
    if (!kLabelKinds.contains(w.labelKinds)) w.labelKinds = QStringLiteral("all");
    w.labelFontPx = std::clamp(w.labelFontPx, 8, 16);

    map.ageMinutes = std::clamp(map.ageMinutes, 0, 30);   // 0: Live
    if (!kMapShows.contains(map.show)) map.show = QStringLiteral("all");
    map.brightness = std::clamp(map.brightness, 20, 100);
}

Ft8ToolConfig Ft8ToolConfig::fromDocument(const QJsonObject& doc)
{
    Ft8ToolConfig c;
    const QJsonObject set =
        doc.value(QStringLiteral("sets")).toObject().value(activeName(doc)).toObject();

    const QJsonObject st = set.value(QStringLiteral("station")).toObject();
    c.station.myCall = stringOr(st, "myCall", c.station.myCall);
    c.station.myGrid = stringOr(st, "myGrid", c.station.myGrid);
    c.station.autoGrid = boolOr(st, "autoGrid", c.station.autoGrid);
    c.station.iaruRegion = intOr(st, "iaruRegion", c.station.iaruRegion);

    const QJsonObject dc = set.value(QStringLiteral("decoder")).toObject();
    c.decoder.mode = stringOr(dc, "mode", c.decoder.mode);
    c.decoder.depth = intOr(dc, "depth", c.decoder.depth);
    c.decoder.enableAp = boolOr(dc, "enableAp", c.decoder.enableAp);
    c.decoder.jt9Path = stringOr(dc, "jt9Path", c.decoder.jt9Path);
    c.decoder.hideAp = boolOr(dc, "hideAp", c.decoder.hideAp);
    c.decoder.rxOffsetHz = intOr(dc, "rxOffsetHz", c.decoder.rxOffsetHz);
    c.decoder.rxGainDb = intOr(dc, "rxGainDb", c.decoder.rxGainDb);
    c.decoder.disableWaterfallClicks =
        boolOr(dc, "disableWaterfallClicks", c.decoder.disableWaterfallClicks);
    {
        const QJsonObject m = dc.value(QStringLiteral("multithread")).toObject();
        Ft8MultithreadSettings& mt = c.decoder.multithread;
        mt.enabled = boolOr(m, "enabled", mt.enabled);
        mt.threads = intOr(m, "threads", mt.threads);
        mt.cycles = intOr(m, "cycles", mt.cycles);
        mt.sensitivity = intOr(m, "sensitivity", mt.sensitivity);
        mt.decoderStart = intOr(m, "decoderStart", mt.decoderStart);
        mt.rxFreqSensitivity = intOr(m, "rxFreqSensitivity", mt.rxFreqSensitivity);
        mt.wideDxSearch = boolOr(m, "wideDxSearch", mt.wideDxSearch);
        mt.hideDupes = boolOr(m, "hideDupes", mt.hideDupes);
    }

    const QJsonObject dp = set.value(QStringLiteral("display")).toObject();
    Display& d = c.display;
    d.decodesFromTop = boolOr(dp, "decodesFromTop", d.decodesFromTop);
    d.insertBlank = boolOr(dp, "insertBlank", d.insertBlank);
    d.detailedBlank = boolOr(dp, "detailedBlank", d.detailedBlank);
    d.showDxcc = boolOr(dp, "showDxcc", d.showDxcc);
    d.principalPrefix = boolOr(dp, "principalPrefix", d.principalPrefix);
    d.dxccAllMessages = boolOr(dp, "dxccAllMessages", d.dxccAllMessages);
    d.miles = boolOr(dp, "miles", d.miles);
    d.showDistance = boolOr(dp, "showDistance", d.showDistance);
    d.showAzimuth = boolOr(dp, "showAzimuth", d.showAzimuth);
    d.eraseOnBandChange = boolOr(dp, "eraseOnBandChange", d.eraseOnBandChange);
    d.alternateErase = boolOr(dp, "alternateErase", d.alternateErase);
    d.fontFamily = stringOr(dp, "fontFamily", d.fontFamily);
    d.fontPt = intOr(dp, "fontPt", d.fontPt);

    const QJsonObject fq = set.value(QStringLiteral("frequencies")).toObject();
    if (fq.value(QStringLiteral("list")).isArray()) {   // absent: WSJT-X's list
        c.frequencies.list.clear();
        for (const QJsonValue& v : fq.value(QStringLiteral("list")).toArray()) {
            const QJsonObject o = v.toObject();
            Ft8FrequencyItem i;
            i.hz = int64Or(o, "hz", 0);
            i.mode = stringOr(o, "mode", QString());
            i.region = intOr(o, "region", 0);
            i.description = stringOr(o, "description", QString());
            i.source = stringOr(o, "source", QString());
            i.start = dateTimeOr(o, "start");
            i.end = dateTimeOr(o, "end");
            i.preferred = boolOr(o, "preferred", false);
            c.frequencies.list.append(i);
        }
    }

    const QJsonObject sv = set.value(QStringLiteral("saving")).toObject();
    const QString wavMode = stringOr(sv, "wav", QString());
    if (wavMode == QLatin1String("decoded")) c.saving.wav = Saving::Wav::Decoded;
    else if (wavMode == QLatin1String("all")) c.saving.wav = Saving::Wav::All;
    c.saving.removeOld = boolOr(sv, "removeOld", c.saving.removeOld);
    const QString splitMode = stringOr(sv, "allTxt", QString());
    if (splitMode == QLatin1String("yearly")) c.saving.allTxt = Saving::AllTxt::Yearly;
    else if (splitMode == QLatin1String("monthly")) c.saving.allTxt = Saving::AllTxt::Monthly;
    else if (splitMode == QLatin1String("disabled")) c.saving.allTxt = Saving::AllTxt::Disabled;
    c.saving.saveDir = stringOr(sv, "saveDir", c.saving.saveDir);
    c.saving.allTxtDir = stringOr(sv, "allTxtDir", c.saving.allTxtDir);

    const QJsonObject wf = set.value(QStringLiteral("waterfall")).toObject();
    Waterfall& w = c.waterfall;
    w.startHz = intOr(wf, "startHz", w.startHz);
    w.endHz = intOr(wf, "endHz", w.endHz);
    w.timeSpanS = intOr(wf, "timeSpanS", w.timeSpanS);
    w.palette = stringOr(wf, "palette", w.palette);
    w.levelMode = stringOr(wf, "levelMode", w.levelMode);
    w.autoOffsetDb = intOr(wf, "autoOffsetDb", w.autoOffsetDb);
    w.autoRangeDb = intOr(wf, "autoRangeDb", w.autoRangeDb);
    w.floorTrackS = doubleOr(wf, "floorTrackS", w.floorTrackS);
    w.manualBottomDb = intOr(wf, "manualBottomDb", w.manualBottomDb);
    w.manualRangeDb = intOr(wf, "manualRangeDb", w.manualRangeDb);
    w.showLabels = boolOr(wf, "showLabels", w.showLabels);
    w.labelKinds = stringOr(wf, "labelKinds", w.labelKinds);
    w.labelFontPx = intOr(wf, "labelFontPx", w.labelFontPx);

    const QJsonObject mp = set.value(QStringLiteral("map")).toObject();
    c.map.ageMinutes = intOr(mp, "ageMinutes", c.map.ageMinutes);
    c.map.show = stringOr(mp, "show", c.map.show);
    c.map.labels = boolOr(mp, "labels", c.map.labels);
    c.map.globe = boolOr(mp, "globe", c.map.globe);
    c.map.paths = boolOr(mp, "paths", c.map.paths);
    c.map.dayNight = boolOr(mp, "dayNight", c.map.dayNight);
    c.map.dark = boolOr(mp, "dark", c.map.dark);
    c.map.brightness = intOr(mp, "brightness", c.map.brightness);

    c.normalize();
    return c;
}

QJsonObject Ft8ToolConfig::toDocument(const QJsonObject& existing, const Ft8ToolConfig& cfg)
{
    Ft8ToolConfig c = cfg;
    c.normalize();

    QJsonObject doc = existing;
    if (!doc.value(QStringLiteral("schema")).isDouble())
        doc.insert(QStringLiteral("schema"), kSchema);   // a newer number stays as it is
    const QString active = activeName(doc);
    doc.insert(QStringLiteral("active"), active);

    QJsonObject sets = doc.value(QStringLiteral("sets")).toObject();
    QJsonObject set = sets.value(active).toObject();

    QJsonObject st = set.value(QStringLiteral("station")).toObject();
    st.insert(QStringLiteral("myCall"), c.station.myCall);
    st.insert(QStringLiteral("myGrid"), c.station.myGrid);
    st.insert(QStringLiteral("autoGrid"), c.station.autoGrid);
    st.insert(QStringLiteral("iaruRegion"), c.station.iaruRegion);
    set.insert(QStringLiteral("station"), st);

    QJsonObject dc = set.value(QStringLiteral("decoder")).toObject();
    dc.insert(QStringLiteral("mode"), c.decoder.mode);
    dc.insert(QStringLiteral("depth"), c.decoder.depth);
    dc.insert(QStringLiteral("enableAp"), c.decoder.enableAp);
    dc.insert(QStringLiteral("jt9Path"), c.decoder.jt9Path);
    dc.insert(QStringLiteral("hideAp"), c.decoder.hideAp);
    dc.insert(QStringLiteral("rxOffsetHz"), c.decoder.rxOffsetHz);
    dc.insert(QStringLiteral("rxGainDb"), c.decoder.rxGainDb);
    dc.insert(QStringLiteral("disableWaterfallClicks"), c.decoder.disableWaterfallClicks);
    {
        const Ft8MultithreadSettings& mt = c.decoder.multithread;
        QJsonObject m = dc.value(QStringLiteral("multithread")).toObject();   // keeps unknown keys
        m.insert(QStringLiteral("enabled"), mt.enabled);
        m.insert(QStringLiteral("threads"), mt.threads);
        m.insert(QStringLiteral("cycles"), mt.cycles);
        m.insert(QStringLiteral("sensitivity"), mt.sensitivity);
        m.insert(QStringLiteral("decoderStart"), mt.decoderStart);
        m.insert(QStringLiteral("rxFreqSensitivity"), mt.rxFreqSensitivity);
        m.insert(QStringLiteral("wideDxSearch"), mt.wideDxSearch);
        m.insert(QStringLiteral("hideDupes"), mt.hideDupes);
        dc.insert(QStringLiteral("multithread"), m);
    }
    set.insert(QStringLiteral("decoder"), dc);

    const Display& d = c.display;
    QJsonObject dp = set.value(QStringLiteral("display")).toObject();
    dp.insert(QStringLiteral("decodesFromTop"), d.decodesFromTop);
    dp.insert(QStringLiteral("insertBlank"), d.insertBlank);
    dp.insert(QStringLiteral("detailedBlank"), d.detailedBlank);
    dp.insert(QStringLiteral("showDxcc"), d.showDxcc);
    dp.insert(QStringLiteral("principalPrefix"), d.principalPrefix);
    dp.insert(QStringLiteral("dxccAllMessages"), d.dxccAllMessages);
    dp.insert(QStringLiteral("miles"), d.miles);
    dp.insert(QStringLiteral("showDistance"), d.showDistance);
    dp.insert(QStringLiteral("showAzimuth"), d.showAzimuth);
    dp.insert(QStringLiteral("eraseOnBandChange"), d.eraseOnBandChange);
    dp.insert(QStringLiteral("alternateErase"), d.alternateErase);
    dp.insert(QStringLiteral("fontFamily"), d.fontFamily);
    dp.insert(QStringLiteral("fontPt"), d.fontPt);
    set.insert(QStringLiteral("display"), dp);

    QJsonObject fq = set.value(QStringLiteral("frequencies")).toObject();
    if (c.frequencies.list == Ft8FrequencyList::defaults()) {
        fq.remove(QStringLiteral("list"));   // stored only once edited
    } else {
        QJsonArray list;
        for (const Ft8FrequencyItem& i : c.frequencies.list)
            list.append(QJsonObject{{QStringLiteral("hz"), double(i.hz)},
                                    {QStringLiteral("mode"), i.mode},
                                    {QStringLiteral("region"), i.region},
                                    {QStringLiteral("description"), i.description},
                                    {QStringLiteral("source"), i.source},
                                    {QStringLiteral("start"), dateTimeText(i.start)},
                                    {QStringLiteral("end"), dateTimeText(i.end)},
                                    {QStringLiteral("preferred"), i.preferred}});
        fq.insert(QStringLiteral("list"), list);
    }
    set.insert(QStringLiteral("frequencies"), fq);

    QJsonObject sv = set.value(QStringLiteral("saving")).toObject();
    sv.insert(QStringLiteral("wav"), c.saving.wav == Saving::Wav::Decoded ? QStringLiteral("decoded")
                                     : c.saving.wav == Saving::Wav::All   ? QStringLiteral("all")
                                                                          : QStringLiteral("none"));
    sv.insert(QStringLiteral("removeOld"), c.saving.removeOld);
    sv.insert(QStringLiteral("allTxt"), c.saving.allTxt == Saving::AllTxt::Yearly    ? QStringLiteral("yearly")
                                        : c.saving.allTxt == Saving::AllTxt::Monthly ? QStringLiteral("monthly")
                                        : c.saving.allTxt == Saving::AllTxt::Disabled ? QStringLiteral("disabled")
                                                                                      : QStringLiteral("none"));
    sv.insert(QStringLiteral("saveDir"), c.saving.saveDir);
    sv.insert(QStringLiteral("allTxtDir"), c.saving.allTxtDir);
    set.insert(QStringLiteral("saving"), sv);

    const Waterfall& w = c.waterfall;
    QJsonObject wf = set.value(QStringLiteral("waterfall")).toObject();
    wf.insert(QStringLiteral("startHz"), w.startHz);
    wf.insert(QStringLiteral("endHz"), w.endHz);
    wf.insert(QStringLiteral("timeSpanS"), w.timeSpanS);
    wf.insert(QStringLiteral("palette"), w.palette);
    wf.insert(QStringLiteral("levelMode"), w.levelMode);
    wf.insert(QStringLiteral("autoOffsetDb"), w.autoOffsetDb);
    wf.insert(QStringLiteral("autoRangeDb"), w.autoRangeDb);
    wf.insert(QStringLiteral("floorTrackS"), w.floorTrackS);
    wf.insert(QStringLiteral("manualBottomDb"), w.manualBottomDb);
    wf.insert(QStringLiteral("manualRangeDb"), w.manualRangeDb);
    wf.insert(QStringLiteral("showLabels"), w.showLabels);
    wf.insert(QStringLiteral("labelKinds"), w.labelKinds);
    wf.insert(QStringLiteral("labelFontPx"), w.labelFontPx);
    set.insert(QStringLiteral("waterfall"), wf);

    QJsonObject mp = set.value(QStringLiteral("map")).toObject();
    mp.insert(QStringLiteral("ageMinutes"), c.map.ageMinutes);
    mp.insert(QStringLiteral("show"), c.map.show);
    mp.insert(QStringLiteral("labels"), c.map.labels);
    mp.insert(QStringLiteral("globe"), c.map.globe);
    mp.insert(QStringLiteral("paths"), c.map.paths);
    mp.insert(QStringLiteral("dayNight"), c.map.dayNight);
    mp.insert(QStringLiteral("dark"), c.map.dark);
    mp.insert(QStringLiteral("brightness"), c.map.brightness);
    set.insert(QStringLiteral("map"), mp);

    sets.insert(active, set);
    doc.insert(QStringLiteral("sets"), sets);
    return doc;
}

Ft8ToolConfig Ft8ToolConfig::load()
{
    auto& s = AppSettings::instance();
    const QString raw = s.value(QString::fromLatin1(kSettingsKey), QString()).toString();
    if (raw.isEmpty()) {
        Ft8ToolConfig c;
        c.normalize();
        return c;
    }
    return fromDocument(QJsonDocument::fromJson(raw.toUtf8()).object());
}

void Ft8ToolConfig::save() const
{
    auto& s = AppSettings::instance();
    const QString key = QString::fromLatin1(kSettingsKey);
    const QJsonObject existing =
        QJsonDocument::fromJson(s.value(key, QString()).toString().toUtf8()).object();
    s.setValue(key, QString::fromUtf8(
        QJsonDocument(toDocument(existing, *this)).toJson(QJsonDocument::Compact)));
    s.save();
}

} // namespace AetherSDR
