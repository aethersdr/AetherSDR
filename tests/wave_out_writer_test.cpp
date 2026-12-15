// WaveOutWriter refuses an output that does not take the layout write() copies,
// rather than opening another format that would play the bytes misread.

#include "core/WaveOutWriter.h"

#include <QAudioDevice>
#include <QCoreApplication>

#include <cstdio>
#include <string>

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

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // A null device takes no format at all, so it stands in for an output that
    // refuses 48 kHz Float without reaching an audio server.
    AetherSDR::WaveOutWriter writer;
    const bool opened = writer.openDevice(QAudioDevice(), 48000, 2);
    report("an output that refuses the writer's layout is not opened",
           !opened && !writer.isOpen());
    report("the refusal names the rate, channel count and format",
           writer.errorString().contains(
               QStringLiteral("does not take 48000 Hz 2-channel Float audio")),
           writer.errorString());

    std::printf("\n%d/%d checks passed\n", g_total - g_failed, g_total);
    return g_failed == 0 ? 0 : 1;
}
