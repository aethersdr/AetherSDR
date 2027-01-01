// The FT8/FT4 window, offscreen, with a stand-in decoder: it decodes while it is open, also when the map switches to the
// globe (on macOS, Qt then hides the window and shows it again), and stops when it closes.
// No radio, audio device, jt9 or socket.
#include "core/AppSettings.h"
#include "core/DxccColorProvider.h"
#include "gui/Ft8Window.h"
#include "gui/Ft8InputMeter.h"
#include <QComboBox>
#include <QPushButton>
#include <QTest>
#include "models/BandSettings.h"
#include "models/Ft8Decoder.h"
#include "models/Ft8LotwUsers.h"
#include "models/Ft8ReceiveModel.h"
#include "models/RadioModel.h"

#include "OfflineMapNetwork.h"
#include "TestSettingsProfile.h"

#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QThread>

#include <cstdio>

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", what);
    if (!ok) { ++failures; }
}

void settle(int ms = 100)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
}

class FakeDecoder final : public Ft8Decoder {
public:
    bool start() override { m_running = true; emit runningChanged(true); return true; }
    void stop() override { if (!m_running) { return; } m_running = false; emit runningChanged(false); }
    bool isRunning() const override { return m_running; }
    bool isBusy() const override { return false; }
    QString workingFolder() const override { return {}; }
    void setSettings(const Ft8DecoderSettings& s) override { settings = s; }
    Ft8MultithreadSettings effectiveMultithread() const override { return settings.multithread; }
    QVector<double> passSeconds(Ft8Mode) const override { return {12.0}; }
    void beginSlot(const Ft8DecoderSlot& s) override { slot = s; }
    void feed(const qint16*, int) override {}
    void dropSlot() override {}
    void discard() override {}

    Ft8DecoderSettings settings;
    Ft8DecoderSlot slot;

private:
    bool m_running = false;
};

} // namespace

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    TestSettingsProfile profile(QStringLiteral("ft8-window"));
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    OfflineMapNetwork offline;
    AppSettings::instance().load();
    {
        Ft8ToolConfig c;
        c.station.myCall = QStringLiteral("K1ABC");
        c.station.myGrid = QStringLiteral("FN42");
        c.saving.allTxt = Ft8ToolConfig::Saving::AllTxt::Disabled;
        c.save();
        // A fresh LoTW list, so that the window doesn't download one.
        QFile lotw(Ft8LotwUsers::cachePath());
        QDir().mkpath(QFileInfo(lotw.fileName()).absolutePath());
        check(lotw.open(QIODevice::WriteOnly) && lotw.write("K1ABC,2026-01-01,00:00:00\n") > 0, "(LoTW list placed)");
    }
    DxccColorProvider dxcc;
    check(dxcc.loadCtyDat(QStringLiteral(AETHER_SOURCE_DIR "/resources/cty.dat")), "(cty.dat loads)");
    RadioModel radio;
    auto* decoder = new FakeDecoder;
    Ft8ReceiveModel model(radio, std::unique_ptr<Ft8Decoder>(decoder));
    {
        Ft8Window window(&model, &dxcc);
        window.setMapBandWithoutSlice(BandSettings::bandForFrequency(0.0));   // as the decodes of a missing slice
        window.show();
        window.startMonitoringAtOpen();
        settle();
        check(model.isRunning() && window.warningText().contains(QLatin1String("no active slice")),
              "the window decodes when it opens, and says that there is no slice");
        auto* band = window.findChild<QComboBox*>(QStringLiteral("ft8BandCombo"));
        auto* mode = window.findChild<QComboBox*>(QStringLiteral("ft8Mode"));
        check(band && !band->accessibleName().isEmpty() && !band->isEnabled()
              && !band->accessibleDescription().isEmpty(), "band explains why it is unavailable");
        check(mode && !mode->accessibleName().isEmpty(), "mode has a name");
        if (mode) {
            const int before = mode->currentIndex();
            QTest::keyClick(mode, Qt::Key_Down);
            check(mode->currentIndex() == before, "closed selector ignores arrow keys");
        }
        window.showWarning(QStringLiteral("<b>sample</b>"));
        auto* warning = window.findChild<QPushButton*>(QStringLiteral("ft8Warning"));
        check(warning && warning->accessibleName() == QStringLiteral("<b>sample</b>")
              && warning->toolTip().contains(QStringLiteral("&lt;b&gt;")), "warning escapes markup");
        if (warning) { QTest::keyClick(warning, Qt::Key_Space); }
        check(window.warningText().isEmpty(), "Space dismisses the warning");
        Ft8InputMeter meter;
        meter.setLevel(1, 1);
        check(meter.readingText().contains(QStringLiteral("LOW")), "low input has text");
        meter.setLevel(30, 90);
        check(meter.readingText().contains(QStringLiteral("CLIP"))
              && meter.accessibleDescription() == meter.readingText(), "clipping has accessible text");
        // QOpenGLWidget::resizeEvent needs a working GL context for the globe.
        if (qEnvironmentVariableIsSet("AETHERSDR_TEST_RADAR_GL")) {
            auto* globe = window.findChild<QCheckBox*>(QStringLiteral("ft8MapGlobe"));
            globe->click();   // the first one: Qt hides the window and shows it again
            settle();
            check(model.isRunning() && window.isVisible(), "switching the map to the globe doesn't stop decoding");
            globe->click();
            settle();
            check(model.isRunning(), "...nor does switching back");
        }
        window.hide();
        settle(50);
        check(!model.isRunning(), "closing the window stops decoding");
    }
    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
