// `get panstats` argument validation and model discovery at the bridge.
//
// The production SpectrumWidget is replaced by a meta-object stand-in so this
// stays a socket-free, offscreen test of the bridge logic itself.

#include "TestSettingsProfile.h"
#include "core/AutomationServer.h"
#include "models/RadioModel.h"

#include <QApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QVariantMap>
#include <QWidget>

#include <cstdio>

namespace AetherSDR {
class AutomationServerTestAccess
{
public:
    static QJsonObject request(AutomationServer& server, const QByteArray& line)
    {
        return server.handleLine(line, nullptr);
    }

    static QString modelNames()
    {
        return AutomationServer::getModelNamesJoined(QStringLiteral(", "));
    }

    static QString modelNamesPiped()
    {
        return AutomationServer::getModelNamesJoined(QStringLiteral("|"));
    }
};
}

// findWidgetsByClass() locates pans by class-name suffix, as the production
// Q_INVOKABLE methods do on AetherSDR::SpectrumWidget.
namespace PanstatsFake {
class SpectrumWidget : public QWidget
{
    Q_OBJECT
public:
    QVariantMap panAnswer;
    QVariantMap schedulerAnswer{
        {QStringLiteral("enabled"), true},
        {QStringLiteral("requests"), 11},
    };
    int resetCalls = 0;
    int schedulerResetCalls = 0;

    Q_INVOKABLE QVariantMap panstatsSnapshot(bool reset)
    {
        if (reset) {
            ++resetCalls;
            panAnswer[QStringLiteral("requests")] = 0;
        }
        return panAnswer;
    }

    Q_INVOKABLE QVariantMap renderSchedulerStatsSnapshot(bool reset)
    {
        if (reset) {
            ++schedulerResetCalls;
            schedulerAnswer[QStringLiteral("requests")] = 0;
        }
        return schedulerAnswer;
    }
};
} // namespace PanstatsFake

namespace {
int failures = 0;

void check(bool ok, const char* description)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", description);
    if (!ok)
        ++failures;
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("automation-panstats"));
    if (!profile.isValid())
        return 1;
    QApplication app(argc, argv);
    AetherSDR::RadioModel radio;
    AetherSDR::AutomationServer server(nullptr);
    server.setRadioModel(&radio);
    const auto request = [&server](const QByteArray& line) {
        return AetherSDR::AutomationServerTestAccess::request(server, line);
    };

    // The model list feeds the missing-model error, unknown-model error and
    // startup banner. It must describe every canonical branch in doGet().
    const QStringList advertised =
        AetherSDR::AutomationServerTestAccess::modelNames().split(
            QStringLiteral(", "), Qt::SkipEmptyParts);
    const QStringList expectedModels{
        QStringLiteral("audio"),        QStringLiteral("dsp"),
        QStringLiteral("hostnb"),       QStringLiteral("clients"),
        QStringLiteral("dax"),          QStringLiteral("waveforms"),
        QStringLiteral("repaintstats"), QStringLiteral("eqstats"),
        QStringLiteral("renderstats"),  QStringLiteral("panstats"),
        QStringLiteral("display"),      QStringLiteral("tracedebug"),
        QStringLiteral("rhi"),          QStringLiteral("wavestats"),
        QStringLiteral("sync"),         QStringLiteral("kiwi"),
        QStringLiteral("txtimer"),      QStringLiteral("serial"),
        QStringLiteral("titlebar"),     QStringLiteral("clock"),
        QStringLiteral("radio"),        QStringLiteral("gps"),
        QStringLiteral("daxtx"),        QStringLiteral("ntp"),
        QStringLiteral("transmit"),     QStringLiteral("cwx"),
        QStringLiteral("equalizer"),    QStringLiteral("meters"),
        QStringLiteral("slices"),       QStringLiteral("pans"),
        QStringLiteral("flags"),        QStringLiteral("slice"),
        QStringLiteral("pan"),
    };
    bool allModelsListed = true;
    for (const QString& model : expectedModels)
        allModelsListed = allModelsListed && advertised.contains(model);
    check(allModelsListed && advertised.size() == expectedModels.size(),
          "banner model list contains every canonical get model exactly once");

    // Each advertised name must still reach a doGet() branch.
    QStringList unhandled;
    for (const QString& model : advertised) {
        const QString error =
            request(QByteArray("get ") + model.toUtf8())
                .value(QStringLiteral("error"))
                .toString();
        if (error.startsWith(QStringLiteral("unknown model:")))
            unhandled << model;
    }
    check(unhandled.isEmpty(),
          "every advertised model reaches a doGet() branch");

    const QString piped =
        AetherSDR::AutomationServerTestAccess::modelNamesPiped();
    QJsonObject reply = request("get");
    check(!reply.value(QStringLiteral("ok")).toBool()
              && reply.value(QStringLiteral("error")).toString()
                     == QStringLiteral("get requires a model (") + piped
                            + QLatin1Char(')'),
          "missing-model error uses the complete shared model list");
    reply = request("get definitelyNotAModel");
    const QString unknownError =
        reply.value(QStringLiteral("error")).toString();
    const QString unknownExpected =
        QStringLiteral("unknown model: definitelyNotAModel (use ")
        + piped + QLatin1Char(')');
    check(!reply.value(QStringLiteral("ok")).toBool()
              && unknownError == unknownExpected,
          "unknown-model error uses the complete shared model list");

    {
        PanstatsFake::SpectrumWidget pan0;
        pan0.setObjectName(QStringLiteral("pan-zero"));
        pan0.panAnswer = {
            {QStringLiteral("panIndex"), 0},
            {QStringLiteral("requests"), 7},
        };
        PanstatsFake::SpectrumWidget pan1;
        pan1.setObjectName(QStringLiteral("pan-one"));
        pan1.panAnswer = {
            {QStringLiteral("panIndex"), 1},
            {QStringLiteral("requests"), 9},
        };

        reply = request("get panstats");
        check(reply.value(QStringLiteral("ok")).toBool()
                  && reply.value(QStringLiteral("pans")).toArray().size() == 2
                  && reply.value(QStringLiteral("renderScheduler"))
                         .toObject()
                         .value(QStringLiteral("enabled"))
                         .toBool(),
              "unfiltered panstats lists every pan and the scheduler");

        reply = request("get panstats 0");
        check(reply.value(QStringLiteral("ok")).toBool()
                  && reply.value(QStringLiteral("pans")).toArray().size() == 1
                  && reply.value(QStringLiteral("pans"))
                         .toArray()
                         .first()
                         .toObject()
                         .value(QStringLiteral("panIndex"))
                         .toInt()
                         == 0,
              "a numeric selector returns only its matching pan");

        reply = request("get panstats 999");
        check(!reply.value(QStringLiteral("ok")).toBool()
                  && reply.value(QStringLiteral("error")).toString()
                         == QStringLiteral(
                             "no panadapter for selector '999'"),
              "an out-of-range pan index is an error");

        reply = request("get panstats NoSuchPan");
        check(!reply.value(QStringLiteral("ok")).toBool()
                  && reply.value(QStringLiteral("error")).toString()
                         == QStringLiteral(
                             "no panadapter for selector 'NoSuchPan'"),
              "an unmatched objectName is an error");

        reply = request("get panstats 0 rest");
        check(!reply.value(QStringLiteral("ok")).toBool()
                  && reply.value(QStringLiteral("error")).toString()
                         == QStringLiteral(
                             "unknown property 'rest' for panstats "
                             "(only 'reset')")
                  && pan0.resetCalls == 0 && pan1.resetCalls == 0
                  && pan0.schedulerResetCalls + pan1.schedulerResetCalls == 0,
              "a mistyped property is rejected before any counters reset");

        reply = request("get panstats reset reset");
        check(!reply.value(QStringLiteral("ok")).toBool()
                  && reply.value(QStringLiteral("error")).toString()
                         == QStringLiteral(
                             "panstats reset must be a selector or a "
                             "property, not both")
                  && pan0.resetCalls == 0 && pan1.resetCalls == 0
                  && pan0.schedulerResetCalls + pan1.schedulerResetCalls == 0,
              "reset cannot be supplied as both selector and property");

        reply = request("get panstats 0 reset");
        check(reply.value(QStringLiteral("ok")).toBool()
                  && pan0.resetCalls == 1 && pan1.resetCalls == 0
                  && pan0.schedulerResetCalls + pan1.schedulerResetCalls == 0
                  && reply.value(QStringLiteral("pans"))
                         .toArray()
                         .first()
                         .toObject()
                         .value(QStringLiteral("requests"))
                         .toInt()
                         == 7,
              "pane reset reports the pre-reset snapshot and resets only that pane");

        reply = request("get panstats reset");
        check(reply.value(QStringLiteral("ok")).toBool()
                  && pan0.resetCalls == 2 && pan1.resetCalls == 1
                  && pan0.schedulerResetCalls + pan1.schedulerResetCalls == 1
                  && reply.value(QStringLiteral("renderScheduler"))
                         .toObject()
                         .value(QStringLiteral("requests"))
                         .toInt()
                         == 0,
              "all-pan reset resets every pane and the shared scheduler");

        reply = request(R"({"cmd":"get","model":"panstats","selector":"0"})");
        check(reply.value(QStringLiteral("ok")).toBool()
                  && reply.value(QStringLiteral("pans"))
                         .toArray()
                         .first()
                         .toObject()
                         .value(QStringLiteral("requests"))
                         .toInt()
                         == 0,
              "JSON requests observe the reset counters");
    }
    QApplication::processEvents();

    reply = request("get panstats");
    check(reply.value(QStringLiteral("ok")).toBool()
              && reply.value(QStringLiteral("pans")).toArray().isEmpty(),
          "an unfiltered session with no local pans is still a valid empty result");

    if (failures == 0)
        std::printf("automation_panstats_test: all checks passed\n");
    return failures == 0 ? 0 : 1;
}

#include "automation_panstats_test.moc"
