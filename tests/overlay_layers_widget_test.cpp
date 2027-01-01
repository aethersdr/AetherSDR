// Socket-free layer invalidation checks on the real widget. The QRhi paint
// loop normally consumes these flags. Clear them between individual inputs.
#include "TestSettingsProfile.h"
#include "gui/SpectrumWidget.h"
#include "gui/SpotLabelPolicy.h"
#include "models/BandPlanManager.h"

#include <QApplication>
#include <QBuffer>
#include <QFile>
#include <QImageReader>
#include <QPainter>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>

using namespace AetherSDR;

namespace AetherSDR {
struct SpectrumOffscreenTestAccess {
    static void clean(SpectrumWidget& w)
    {
        w.m_overlayStaticDirty = w.m_overlayFrequencyDirty = false;
        w.m_overlayBgDirty = w.m_dbmScaleDirty = false;
    }
    static bool scale(const SpectrumWidget& w) { return w.m_overlayStaticDirty; }
    static bool markers(const SpectrumWidget& w) { return w.m_overlayFrequencyDirty; }
    static bool background(const SpectrumWidget& w) { return w.m_overlayBgDirty; }
    static bool manual(const SpectrumWidget& w) { return w.m_flexSquelchLineVisible; }
    static bool hiding(const SpectrumWidget& w) { return w.m_squelchLineHideTimer->isActive(); }
    static void expire(SpectrumWidget& w)
    {
        w.m_squelchLineHideTimer->stop();
        QMetaObject::invokeMethod(w.m_squelchLineHideTimer, "timeout");
    }
    static bool filterTimer(const SpectrumWidget& w) { return w.m_spotFilterRefresh.isActive(); }
    static void expireFilter(SpectrumWidget& w)
    {
        w.m_spotFilterRefresh.stop();
        QMetaObject::invokeMethod(&w.m_spotFilterRefresh, "timeout");
    }
    static void feedFloor(SpectrumWidget& w) { w.m_sqlNoiseFloorDbm = -111.0f; }
    static bool previewUses(SpectrumWidget& w, double expected)
    {
        w.m_wfPipelineMode = WaterfallPipelineMode::RowFrequencyFrames;
        w.m_wfFrameTexReady = true;
        const bool available = w.updateFrequencyPreview(14.1, 0.2, 14.12, 0.2);
        w.m_frequencyPreviewActive = false;
        w.m_wfFrameTexReady = false;
        return available && w.m_frequencyPreviewOverlayBaseCenterMhz == expected;
    }
    static void flagAt(SpectrumWidget& w, const QRect& area) { w.m_vfoFlagAreas = {area}; }
    static bool passbandAt(SpectrumWidget& w, const QPoint& at, bool preview)
    {
        QImage pixels(w.size(), QImage::Format_ARGB32_Premultiplied);
        pixels.fill(Qt::transparent);
        QPainter painter(&pixels);
        w.m_frequencyPreviewActive = preview;
        w.drawSliceMarkers(painter, QRect(0, 0, w.width(), 300), QRect());
        w.m_frequencyPreviewActive = false;
        painter.end();
        return pixels.pixelColor(at).alpha() > 0;
    }
    static QImage picture(SpectrumWidget& w, const QSize& size) { return w.scaledBackground(size); }
    static bool dragReusesPhoto(SpectrumWidget& w)
    {
        w.m_draggingDivider = true;
        const bool first = w.scaledBackground(QSize(640, 210)).size() == QSize(640, 210);
        const qint64 decoded = w.m_bgDragSource.cacheKey();
        const bool second = w.scaledBackground(QSize(640, 220)).size() == QSize(640, 220);
        w.m_draggingDivider = false;
        return first && second && !w.m_bgDragSource.isNull()
            && w.m_bgDragSource.cacheKey() == decoded;
    }
    static int x(const SpectrumWidget& w, double mhz) { return w.mhzToX(mhz); }
    static void pointer(SpectrumWidget& w, const QPoint& at) { w.updateTrackedCursorState(at, true); }
    static void ageConfirmations(SpectrumWidget& w, qint64 ms)
    {
        for (qint64& stamp : w.m_spotConfirmedMs) { stamp -= ms; }
    }
    static void paintIfDirty(SpectrumWidget& w)
    {
        if (!markers(w)) { return; }
        QImage pixels(w.size(), QImage::Format_ARGB32_Premultiplied);
        pixels.fill(Qt::transparent);
        QPainter painter(&pixels);
        w.drawSpotMarkers(painter, pixels.rect());
        clean(w);
    }
    static QPoint firstLabel(const SpectrumWidget& w)
    {
        return w.m_spotClickRects.isEmpty() ? QPoint(-1, -1) : w.m_spotClickRects.first().rect.center();
    }
    static int spotAt(const SpectrumWidget& w, const QPoint& point)
    {
        return SpotLabelPolicy::resolveLabelHit(w.m_spotClickRects, w.m_spotMarkers, point).spotId;
    }
    static QImage tape(SpectrumWidget& w, bool bold)
    {
        QImage pixels(800, 360, QImage::Format_ARGB32_Premultiplied);
        pixels.fill(Qt::transparent);
        QPainter painter(&pixels);
        QFont f = painter.font();
        f.setBold(bold);
        painter.setFont(f);
        w.drawDbmScaleLabels(painter, pixels.rect(), -30.0f, 80.0f);
        return pixels;
    }
};
} // namespace AetherSDR

namespace {
using Access = SpectrumOffscreenTestAccess;
int failures = 0;

void check(bool ok, const char* message)
{
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", message);
    failures += !ok;
}

void prepare(SpectrumWidget& w)
{
    w.resize(1200, 600);
    w.setFrequencyRangeImmediate(14.1, 0.2);
    w.setSliceOverlay(0, 14.1, 100, 2900, false, true, QStringLiteral("USB"));
}

void layers()
{
    BandPlanManager manager;
    SpectrumWidget w;
    prepare(w);
    w.setBandPlanManager(&manager);
    const auto frequencyOnly = [&](auto change, const char* name) {
        Access::clean(w);
        change();
        check(Access::markers(w) && !Access::scale(w) && !Access::background(w), name);
    };
    frequencyOnly([&] { w.setShowBandPlan(false); }, "hide band plan");
    frequencyOnly([&] { w.setBandPlanFontSize(12); }, "resize band plan");
    frequencyOnly([&] { w.setBandPlanShowSpots(false); }, "hide band plan spots");
    frequencyOnly([&] { emit manager.planChanged(); }, "band plan content changed");
    frequencyOnly([&] { w.setShowSpots(false); }, "hide DX spots");
    frequencyOnly([&] { w.setShowSpots(true); }, "restore DX spots");
    frequencyOnly([&] { w.setShowSHistory(true); }, "show S-History");
    frequencyOnly([&] { w.setShowSHistoryQrm(true); }, "show QRM");
    frequencyOnly([&] { w.setSmartSpotFilter(true, 1); }, "enable smart filtering");
    frequencyOnly([&] { w.setSmartSpotFilterOpacity(35); }, "change dimming");
    frequencyOnly([&] { w.setSmartSpotFilterMatchHz(2500); }, "change match distance");
    frequencyOnly([&] { w.setSmartSpotFilterDelayS(0); }, "change warmup");
    Access::clean(w);
    w.setShowSpots(true);
    w.setSmartSpotFilter(true);
    w.setSmartSpotFilterOpacity(35);
    w.setBandPlanFontSize(12);
    check(!Access::markers(w), "repeated display sync reuses the existing frequency layer");

    Access::clean(w);
    w.setFreqGridSpacing(25);
    check(Access::scale(w), "grid spacing repaints the frequency scale");
    check(Access::previewUses(w, 14.1), "pending scale alone leaves the old marker origin");
    Access::clean(w);
    w.setFreqScaleFontPt(14);
    check(Access::scale(w) && Access::markers(w) && Access::background(w),
          "a taller scale adjusts all spectrum geometry");
    check(Access::previewUses(w, 14.12), "pending markers use the new preview origin");
    Access::clean(w);
    w.setDbmRange(-110, -30);
    check(!Access::markers(w), "ordinary dBm changes keep the frequency layer");
    w.setSliceOverlayAdaptive(0, true);
    Access::clean(w);
    w.setDbmRange(-120, -40);
    check(Access::markers(w), "adaptive markers follow the dBm range");
    check(Access::tape(w, true) == Access::tape(w, false),
          "label weights match between a full rebuild and a dBm strip update");
}

void passbandBehindFlag()
{
    SpectrumWidget w;
    prepare(w);
    const int middle = (Access::x(w, 14.1001) + Access::x(w, 14.1029)) / 2;
    const QPoint covered(middle, 100);
    const QPoint below(middle, 250);
    check(Access::passbandAt(w, covered, false), "a passband without a flag is whole");
    Access::clean(w);
    check(Access::previewUses(w, 14.1), "a whole passband needs no redraw for a drag");

    Access::flagAt(w, QRect(middle - 60, 20, 120, 160));
    check(!Access::passbandAt(w, covered, false), "the passband stops at a flag");
    check(Access::passbandAt(w, below, false), "the passband continues below the flag");
    Access::clean(w);
    check(Access::previewUses(w, 14.12), "a cut passband is redrawn when a drag starts");
    check(Access::passbandAt(w, covered, true), "the passband is whole during a drag");
}

void floorAndHover()
{
    SpectrumWidget w;
    prepare(w);
    const auto feed = [&](float dbm) {
        for (int i = 0; i < 60; ++i) { w.updateSpectrum(QVector<float>(1024, dbm)); }
    };
    feed(-110.0f);
    Access::clean(w);
    feed(-95.0f);
    check(!Access::markers(w), "a moving noise floor alone keeps the frequency layer");
    w.setSliceOverlayAdaptive(0, true);
    feed(-95.0f);
    Access::clean(w);
    feed(-95.0f);
    check(!Access::markers(w), "a steady noise floor keeps the adaptive markers");
    feed(-110.0f);
    check(Access::markers(w), "adaptive markers follow the measured noise floor");

    w.setShowTuneGuides(false);
    w.setShowCursorFreq(true);
    const QPoint at(Access::x(w, 14.06), 100);
    Access::pointer(w, at);
    w.setTnfMarkers({{1, 14.06, 1000, 1, false}});
    Access::clean(w);
    Access::pointer(w, at);
    check(Access::scale(w), "a TNF under a still pointer hides the cursor readout");
    w.setTnfMarkers({});
    Access::clean(w);
    Access::pointer(w, at);
    check(Access::scale(w), "removing that TNF restores the cursor readout");
}

void sql()
{
    SpectrumWidget w;
    prepare(w);
    w.setSquelchLine(true, 30);
    check(Access::manual(w) && Access::hiding(w), "manual threshold starts a timer");
    Access::expire(w);
    w.setSquelchLine(true, 30);
    check(!Access::manual(w) && !Access::hiding(w), "unchanged status leaves the line hidden");
    w.setAutoSquelchEnable(true, true);
    w.setSquelchLine(true, 30);
    check(Access::manual(w) && !Access::hiding(w), "Auto pins the line at the same level");
    w.setAutoSquelchEnable(true, false);
    Access::feedFloor(w);
    w.clearKiwiSdrSquelchLine();
    w.setSquelchLine(true, 30);
    check(Access::hiding(w), "clearing a background floor preserves the manual timer");
}

SpectrumWidget::SpotMarker marker(int id, const char* call, double mhz)
{
    SpectrumWidget::SpotMarker spot{};
    spot.index = id;
    spot.callsign = QString::fromLatin1(call);
    spot.freqMhz = mhz;
    spot.mode = QStringLiteral("USB");
    return spot;
}

void spots()
{
    SpectrumWidget w;
    prepare(w);
    const auto hidden = marker(10, "ZL1AA", 7.1);
    auto a = marker(11, "AA1AA", 14.055);
    const auto b = marker(12, "BB2BB", 14.14);
    w.setSpotMarkers({hidden, a, b});
    Access::paintIfDirty(w);
    const QPoint hit = Access::firstLabel(w);
    check(Access::spotAt(w, hit) == 11, "first painted label belongs to AA1AA");
    w.setSpotMarkers({a, b});
    check(Access::spotAt(w, hit) != 12, "old geometry never targets BB2BB while paint is queued");
    Access::paintIfDirty(w);
    check(Access::spotAt(w, hit) == 11, "an expired off-screen prefix cannot redirect a click");
    w.setSpotMarkers({hidden, a, b});
    Access::paintIfDirty(w);
    w.setSpotMarkers({a, b, hidden});
    Access::paintIfDirty(w);
    check(Access::spotAt(w, hit) == 11, "equal-size off-screen reorder preserves hit identity");
    w.setSpotMarkers({a, b, marker(23, "ZL2BB", 7.2)});
    check(!Access::markers(w), "off-screen edits with unchanged visible indices skip a repaint");
    w.setSmartSpotFilter(true);
    w.setSHistoryMarkers({a});
    Access::paintIfDirty(w);
    check(Access::filterTimer(w), "a quiet spot list still schedules the end of warmup");
    Access::expireFilter(w);
    check(Access::markers(w), "filter expiry repaints the cached labels");
    w.setSmartSpotFilterDelayS(0);
    Access::paintIfDirty(w);
    // Three quiet minutes without a repaint must not use up the grace period.
    Access::ageConfirmations(w, 180000);
    w.setSHistoryMarkers({hidden});
    Access::paintIfDirty(w);
    check(Access::filterTimer(w), "lost confirmation schedules the end of its grace period");
    Access::expireFilter(w);
    w.setSHistoryMarkers({hidden});
    Access::paintIfDirty(w);
    w.setSHistoryMarkers({});
    check(Access::markers(w), "last off-screen history entry affects smart dimming");
    Access::clean(w);
    a.mode = QStringLiteral("CW");
    w.setSpotMarkers({a, b, marker(23, "ZL2BB", 7.2)});
    check(Access::markers(w), "a mode change can change a spot's dimming");
    w.setSpotMarkers({});
    Access::paintIfDirty(w);
    check(Access::firstLabel(w).x() < 0, "an empty list leaves no old hit areas");
    w.setSmartSpotFilter(false);
    w.setShowSHistory(true);
    w.setSHistoryMarkers({b});
    Access::paintIfDirty(w);
    const QPoint history = Access::firstLabel(w);
    w.setSpotMarkers({hidden});
    Access::paintIfDirty(w);
    check(history.x() >= 0 && Access::spotAt(w, history) == -1,
          "off-screen DX arrivals never turn a history label into a station menu");
}

void rotatedPhoto()
{
    if (!QImageReader::supportedImageFormats().contains("jpeg")) { return; }
    QTemporaryDir dir;
    QByteArray photo;
    QBuffer buffer(&photo);
    QImage image(160, 120, QImage::Format_RGB32);
    image.fill(Qt::red);
    QPainter bands(&image);
    bands.fillRect(0, image.height() / 2, image.width(), image.height() / 2, Qt::blue);
    bands.end();
    if (!dir.isValid() || !buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "JPEG")) {
        check(false, "write JPEG fixture");
        return;
    }
    buffer.close();
    // APP1 with little-endian TIFF orientation 6 (rotate 90 degrees).
    photo.insert(2, QByteArray::fromHex("ffe1002245786966000049492a0008000000"
                                      "010012010300010000000600000000000000"));
    QFile file(dir.filePath(QStringLiteral("portrait.jpg")));
    check(file.open(QFile::WriteOnly) && file.write(photo) == photo.size(), "save EXIF fixture");
    file.close();
    QImageReader reader(file.fileName());
    check(reader.transformation().testFlag(QImageIOHandler::TransformationRotate90),
          "decoder sees orientation 6");
    SpectrumWidget w;
    w.setBackgroundImage(file.fileName());
    const QSize target(580, 115);
    const QImage result = Access::picture(w, target);
    check(result.size() == target, "oriented photo fills a wide background");
    check(result.size() == target && result.pixelColor(10, 50).blue() > 200
              && result.pixelColor(target.width() - 10, 50).red() > 200,
          "EXIF 6 rotates the lower blue band to the left before display");
    check(QFile::remove(file.fileName())
              && Access::picture(w, QSize(640, 200)).size() == QSize(640, 200),
          "a deleted photo still fills a resized background");
    check(Access::dragReusesPhoto(w), "a divider drag decodes the photo once");
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("overlay-layers-widget"));
    qputenv("AETHER_WF_GPU_PREVIEW", "1");
    QApplication app(argc, argv);
    layers();
    passbandBehindFlag();
    floorAndHover();
    sql();
    spots();
    rotatedPhoto();
    return failures ? 1 : 0;
}
