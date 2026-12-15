// WaveOutWriter tries one real start in the layout write() copies, and refuses
// the output when that start fails, rather than opening another format that
// would play the bytes misread. The sink start is injected, so no audio server
// is reached.

#include "core/WaveOutWriter.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QCoreApplication>
#include <QList>

#include <cstdio>
#include <string>

namespace AetherSDR {

class WaveOutWriterTestAccess {
public:
    static void installStart(WaveOutWriter& writer,
                             std::function<QAudio::Error(const QAudioFormat&)> start)
    {
        writer.m_startSinkForTest = std::move(start);
    }
};

} // namespace AetherSDR

namespace {

int g_failed = 0;
int g_total = 0;

void report(const std::string& name, bool ok, const QString& detail = {})
{
    ++g_total;
    std::printf("%s %s %s\n", ok ? "[ OK ]" : "[FAIL]", name.c_str(),
                ok ? "" : qPrintable(detail));
    if (!ok) ++g_failed;
}

bool isWriterLayout(const QAudioFormat& f)
{
    return f.sampleRate() == 48000 && f.channelCount() == 2
        && f.sampleFormat() == QAudioFormat::Float;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    using AetherSDR::WaveOutWriter;
    using AetherSDR::WaveOutWriterTestAccess;

    {
        WaveOutWriter writer;
        QList<QAudioFormat> tried;
        WaveOutWriterTestAccess::installStart(writer, [&tried](const QAudioFormat& f) {
            tried << f;
            return QAudio::OpenError;
        });
        const bool opened = writer.openDevice(QAudioDevice(), 48000, 2);
        report("a failed start refuses the output", !opened && !writer.isOpen());
        report("exactly one start is tried, in the writer's own layout",
               tried.size() == 1 && isWriterLayout(tried.first()),
               QStringLiteral("%1 start(s)").arg(tried.size()));
        report("the refusal names the rate, channel count and format",
               writer.errorString().contains(
                   QStringLiteral("refused 48000 Hz 2-channel Float audio")),
               writer.errorString());
    }
    {
        // A start that succeeds opens, even where isFormatSupported() would
        // say no (#4641); the null device here supports no format at all.
        WaveOutWriter writer;
        QList<QAudioFormat> tried;
        WaveOutWriterTestAccess::installStart(writer, [&tried](const QAudioFormat& f) {
            tried << f;
            return QAudio::NoError;
        });
        const bool opened = writer.openDevice(QAudioDevice(), 48000, 2);
        report("a successful start opens without consulting isFormatSupported()",
               opened && tried.size() == 1 && isWriterLayout(tried.first())
                   && writer.errorString().isEmpty(),
               writer.errorString());
    }

    std::printf("\n%d/%d checks passed\n", g_total - g_failed, g_total);
    return g_failed == 0 ? 0 : 1;
}
