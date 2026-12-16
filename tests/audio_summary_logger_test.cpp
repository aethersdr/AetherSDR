#include "core/AudioSummaryLogger.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QList>
#include <QLoggingCategory>
#include <QString>
#include <QStringList>

#include <cstdio>
#include <cstring>

using namespace AetherSDR;

namespace {

struct Record {
    QtMsgType type;
    QString message;
};

QList<Record> g_records;
int g_failed = 0;

void report(const char* name, bool ok)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok)
        ++g_failed;
}

void captureSummary(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    if (ctx.category && std::strcmp(ctx.category, "aether.audio.summary") == 0)
        g_records.push_back({type, msg});
}

// Each line of the formatted summary arrives as its own record, in order.
bool oneRecordPerLine(const QString& formatted, QtMsgType type)
{
    const QStringList lines = formatted.split(QLatin1Char('\n'));
    if (lines.size() < 2 || g_records.size() != lines.size())
        return false;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const Record& r = g_records.at(i);
        if (r.type != type || r.message != lines.at(i) || r.message.contains(QLatin1Char('\n')))
            return false;
    }
    return true;
}

QJsonObject startupDevices(const QString& output)
{
    QJsonObject selectedOutput;
    selectedOutput.insert(QStringLiteral("description"), output);
    QJsonObject devices;
    devices.insert(QStringLiteral("selected_output"), selectedOutput);
    return devices;
}

void testStartupSummarySplitsAndDeduplicates()
{
    g_records.clear();
    const QJsonObject devices = startupDevices(QStringLiteral("Speakers"));
    AudioSummaryLogger::logStartupEnvironment(devices);
    report("startup summary: one Info record per line",
           oneRecordPerLine(AudioSummaryLogger::formatStartupEnvironment(devices), QtInfoMsg));
    report("startup summary: header is the first record",
           !g_records.isEmpty() && g_records.first().message == QStringLiteral("Audio startup summary:"));

    g_records.clear();
    AudioSummaryLogger::logStartupEnvironment(devices);
    report("startup summary: an unchanged summary is not logged again", g_records.isEmpty());

    g_records.clear();
    const QJsonObject changed = startupDevices(QStringLiteral("Headphones"));
    AudioSummaryLogger::logStartupEnvironment(changed);
    report("startup summary: a changed summary is logged again, one record per line",
           oneRecordPerLine(AudioSummaryLogger::formatStartupEnvironment(changed), QtInfoMsg));
}

void testOpenFailureSummarySplits()
{
    g_records.clear();
    AudioSummaryLogger::OpenFailureSummary summary;
    summary.path = QStringLiteral("rx");
    summary.backend = QStringLiteral("QAudioSink");
    summary.deviceDescription = QStringLiteral("Speakers");
    summary.attemptedFormats = QStringLiteral("48000Hz Float");
    summary.failureReason = QStringLiteral("open failed");
    summary.fallbackReason = QStringLiteral("tried 24000Hz");
    AudioSummaryLogger::logOpenFailure(summary);
    report("open failure summary: one Info record per line",
           oneRecordPerLine(AudioSummaryLogger::formatOpenFailure(summary), QtInfoMsg));
}

void testTxCaptureHealthSplitsAtEachLevel()
{
    AudioSummaryLogger::TxCaptureHealthSummary summary;
    summary.reason = QStringLiteral("stop");
    summary.deviceDescription = QStringLiteral("Microphone");
    summary.state = QStringLiteral("Stopped");
    summary.error = QStringLiteral("NoError");

    g_records.clear();
    AudioSummaryLogger::logTxCaptureHealth(summary, false);
    report("TX capture health: one Info record per line",
           oneRecordPerLine(AudioSummaryLogger::formatTxCaptureHealth(summary), QtInfoMsg));

    g_records.clear();
    AudioSummaryLogger::logTxCaptureHealth(summary, true);
    report("TX capture health anomaly: one Warning record per line",
           oneRecordPerLine(AudioSummaryLogger::formatTxCaptureHealth(summary), QtWarningMsg));
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QLoggingCategory::setFilterRules(QStringLiteral("aether.audio.summary.info=true"));
    qInstallMessageHandler(captureSummary);

    testStartupSummarySplitsAndDeduplicates();
    testOpenFailureSummarySplits();
    testTxCaptureHealthSplitsAtEachLevel();

    qInstallMessageHandler(nullptr);
    std::printf("%s\n", g_failed == 0 ? "all passed" : "FAILURES");
    return g_failed == 0 ? 0 : 1;
}
