// Decodes recorded FT8 slots as if they were on the air: each file fills one UTC slot, in real time, through
// Ft8ReceiveModel's live path (the early passes, no disk-data flag). See README.md.
//   ft8_live_decode <jt9> <start, seconds since the epoch, a multiple of 15> <wav>...
// Prints one line per decode: file number, SNR, DT, Hz, pass, message (tab separated). Opens no radio, audio
// device, socket or window.
#include "models/Ft8ReceiveModel.h"
#include "models/Ft8ReplayFile.h"
#include "models/RadioModel.h"

#include "TestSettingsProfile.h"

#include <QApplication>
#include <QTimer>

#include <cstdio>

namespace AetherSDR {
class Ft8ReceiveModelTestAccess {
public:
    static void feed(Ft8ReceiveModel& model, const float* samples, int count, qint64 captureMs, qint64 nowMs)
    {
        model.ingest(samples, count, captureMs, nowMs, false);
    }
};
} // namespace AetherSDR

using namespace AetherSDR;

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("ft8-live-decode"));
    QApplication app(argc, argv);
    const qint64 start = argc > 3 ? QByteArray(argv[2]).toLongLong() * 1000 : 0;
    if (start <= 0 || start % 15000 != 0) {
        std::fprintf(stderr, "usage: ft8_live_decode <jt9> <slot start, seconds since the epoch> <wav>...\n");
        return 2;
    }
    constexpr int kSlotSamples = 180000;
    std::vector<float> audio;
    for (int i = 3; i < argc; ++i) {
        std::vector<qint16> pcm;
        QString why;
        if (!Ft8Replay::readWav(QString::fromLocal8Bit(argv[i]), &pcm, &why)) {
            std::fprintf(stderr, "%s: %s\n", argv[i], qPrintable(why));
            return 2;
        }
        pcm.resize(kSlotSamples, 0);
        for (qint16 s : pcm) { audio.push_back(float(s) / 32767.0f); }
    }
    const int files = argc - 3;

    RadioModel radio;
    Ft8ReceiveModel model(radio);
    Ft8ToolConfig config;
    config.station.myCall = QStringLiteral("K1ABC");
    config.station.myGrid = QStringLiteral("FN42");
    config.decoder.jt9Path = QString::fromLocal8Bit(argv[1]);
    config.saving.allTxt = Ft8ToolConfig::Saving::AllTxt::Disabled;
    model.setConfig(config);
    QObject::connect(&model, &Ft8ReceiveModel::statusChanged,
                     [](const QString& text) { std::fprintf(stderr, "%s\n", qPrintable(text)); });
    QObject::connect(&model, &Ft8ReceiveModel::decoded, [start](const Ft8Decode& d) {
        std::printf("%d\t%d\t%.1f\t%d\t%d\t%s\n", int((d.slotStartMs - start) / 15000), d.snr, d.dt, d.hz, d.stage,
                    qPrintable(d.message));
    });
    if (!model.start()) { return 3; }

    constexpr std::size_t kChunk = 1200;   // 100 ms
    std::size_t at = 0;
    QTimer feed;
    feed.setTimerType(Qt::PreciseTimer);
    QObject::connect(&feed, &QTimer::timeout, [&] {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        while (at + kChunk <= audio.size() && start + qint64((at + kChunk) / 12) <= now) {
            Ft8ReceiveModelTestAccess::feed(model, audio.data() + at, int(kChunk), start + qint64(at / 12), now);
            at += kChunk;
        }
        if (now > start + qint64(files) * 15000 + 6000) {   // the last slot's late pass is done
            const bool ran = model.isRunning();
            model.stop();
            app.exit(ran ? 0 : 3);
        }
    });
    feed.start(20);
    return app.exec();
}
