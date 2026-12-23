// The FT8/FT4 window, offscreen, given decodes and settings from a JSON file: prints what it shows of each decode.
// highlight.py and filters.py compare that with WSJT-X; see README.md.
//   ft8_window_driver <input.json>
// Input: ctyFile, adif, lotw (a CSV, optional), jt9 (only its folder matters, for ALLCALL7.TXT), band, dialMhz and
// cases, each with a name, a `settings` document as Ft8ToolConfig stores it, and jt9's own output lines.
// Settings, log and lists are the input's: the user's are never read. No radio, audio device, decoder or network.
#include "core/DxccColorProvider.h"
#include "core/ThemeManager.h"
#include "gui/Ft8Window.h"
#include "models/Ft8Decoder.h"
#include "models/Ft8Highlighter.h"
#include "models/Ft8LotwUsers.h"
#include "models/Ft8ReceiveModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include "OfflineMapNetwork.h"
#include "TestSettingsProfile.h"

#include <QApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTableWidget>
#include <QThread>

#include <cstdio>

namespace AetherSDR {
class Ft8ReceiveModelTestAccess {
public:
    static void feed(Ft8ReceiveModel& model, const std::vector<float>& samples, qint64 captureMs)
    {
        model.ingest(samples.data(), int(samples.size()), captureMs, captureMs, false);
    }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {

void print(const QJsonObject& o)
{
    std::printf("%s\n", QJsonDocument(o).toJson(QJsonDocument::Compact).constData());
}

[[noreturn]] void die(const QString& why)
{
    std::fprintf(stderr, "ft8_window_driver: %s\n", qPrintable(why));
    std::exit(2);
}

void settle(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
}

// Hands the lines to the receive model as jt9's decoder does.
class LineDecoder final : public Ft8Decoder {
public:
    bool start() override { m_running = true; emit runningChanged(true); return true; }
    void stop() override { if (!m_running) { return; } m_running = false; emit runningChanged(false); }
    bool isRunning() const override { return m_running; }
    bool isBusy() const override { return false; }
    QString workingFolder() const override { return {}; }
    void setSettings(const Ft8DecoderSettings&) override {}
    Ft8MultithreadSettings effectiveMultithread() const override { return {}; }
    QVector<double> passSeconds(Ft8Mode) const override { return {12.0}; }
    void beginSlot(const Ft8DecoderSlot& s) override { m_slot = s; }
    void feed(const qint16*, int) override {}
    void dropSlot() override {}
    void discard() override {}
    // "hhmmss snr dt hz ~  message", the message from column 24.
    void decode(const QString& line)
    {
        Ft8DecodedMessage m;
        m.snr = line.mid(6, 4).trimmed().toInt();
        m.dt = line.mid(10, 5).trimmed().toDouble();
        m.hz = line.mid(15, 5).trimmed().toInt();
        m.message = line.mid(24).simplified();
        m.line = line;
        emit decoded(m_slot, 50, m);
    }

private:
    Ft8DecoderSlot m_slot;
    bool m_running = false;
};

QTableWidget* tableNamed(QWidget& w, const char* name)
{
    for (QTableWidget* t : w.findChildren<QTableWidget*>()) {
        if (t->accessibleName() == QLatin1String(name)) { return t; }
    }
    die(QStringLiteral("no table named %1").arg(QLatin1String(name)));
}

// A decode is found again in a table by its audio frequency and message.
int rowOf(const QTableWidget* t, const QString& line)
{
    const QString hz = line.mid(15, 5).trimmed();
    const QString message = line.mid(24).simplified();
    for (int r = 0; r < t->rowCount(); ++r) {
        if (t->item(r, 4) && t->item(r, 3)->text().trimmed() == hz && t->item(r, 4)->text() == message) { return r; }
    }
    return -1;
}

// The rule whose color the row is drawn in; empty: no rule's.
QString ruleOf(const QTableWidgetItem* item, const Ft8ToolConfig::Highlight& highlight)
{
    const QVariant v = item->data(Qt::ForegroundRole);
    if (!v.isValid()) { return {}; }
    const QColor drawn = v.typeId() == QMetaType::QBrush ? v.value<QBrush>().color() : v.value<QColor>();
    const QColor background = ThemeManager::instance().color(QStringLiteral("color.canon.nested"));
    QString key;
    for (const Ft8ToolConfig::Highlight::Rule& r : highlight.rules) {
        if (!r.enabled || Ft8Highlighter::readable(QColor(r.color), background).rgb() != drawn.rgb()) { continue; }
        if (!key.isEmpty()) { die(QStringLiteral("the rules %1 and %2 have one color").arg(key, r.key)); }
        key = r.key;
    }
    if (key.isEmpty()) { die(QStringLiteral("%1 is no rule's color").arg(drawn.name())); }
    return key;
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("ft8-window-driver"));
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    OfflineMapNetwork offline;
    QFile in(argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString());
    if (!in.open(QIODevice::ReadOnly)) { die(QStringLiteral("usage: ft8_window_driver <input.json>")); }
    const QJsonObject doc = QJsonDocument::fromJson(in.readAll()).object();

    if (const QString lotw = doc.value("lotw").toString(); !lotw.isEmpty()) {
        // The window's own copy of the list, new enough that it isn't fetched again.
        const QString cache = Ft8LotwUsers::cachePath();
        if (!QDir().mkpath(QFileInfo(cache).absolutePath()) || !QFile::copy(lotw, cache)) {
            die(QStringLiteral("can't place the LoTW list"));
        }
    }
    DxccColorProvider dxcc;
    if (!dxcc.loadCtyDat(doc.value("ctyFile").toString())) { die(QStringLiteral("can't read cty.dat")); }
    dxcc.enableWorkedBefore();
    bool imported = false;
    QObject::connect(&dxcc, &DxccColorProvider::importFinished, &app, [&imported] { imported = true; });
    dxcc.importAdifFile(doc.value("adif").toString());
    for (int i = 0; i < 1000 && !imported; ++i) { settle(10); }
    if (!imported) { die(QStringLiteral("the log was not read")); }
    print({{"qsos", dxcc.qsoCount()}});

    RadioModel radio;
    for (const QJsonValue& value : doc.value("cases").toArray()) {
        const QJsonObject c = value.toObject();
        Ft8ToolConfig config = Ft8ToolConfig::fromDocument(c.value("settings").toObject());
        config.saving.allTxt = Ft8ToolConfig::Saving::AllTxt::Disabled;
        config.decoder.jt9Path = doc.value("jt9").toString();
        config.highlight.lotwUrl = QStringLiteral("http://127.0.0.1:9/");

        auto* decoder = new LineDecoder;
        Ft8ReceiveModel model(radio, std::unique_ptr<Ft8Decoder>(decoder));
        model.setConfig(config);
        SliceModel slice(0);
        slice.setFrequency(doc.value("dialMhz").toDouble());
        model.setSlice(&slice);
        Ft8Window window(&model, &dxcc);
        window.show();
        window.startMonitoringAtOpen();
        settle(100);
        if (!doc.value("lotw").toString().isEmpty()) {   // the window reads the list on a worker thread
            const auto* users = window.findChild<Ft8LotwUsers*>();
            for (int i = 0; i < 1000 && users && users->count() == 0; ++i) { settle(10); }
            if (!users || users->count() == 0) { die(QStringLiteral("the LoTW list was not read")); }
        }
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Ft8ReceiveModelTestAccess::feed(model, std::vector<float>(1200, 0.0f), now - now % 15000);
        const QJsonArray lines = c.value("lines").toArray();
        for (const QJsonValue& line : lines) { decoder->decode(line.toString()); }

        const QTableWidget* band = tableNamed(window, "FT8 Band activity");
        const QTableWidget* rx = tableNamed(window, "FT8 RX/QSO");
        for (int i = 0; i < lines.size(); ++i) {
            const QString line = lines.at(i).toString();
            const int row = rowOf(band, line);
            QJsonObject o{{"case", c.value("name")}, {"i", i}, {"band", row >= 0}, {"rx", rowOf(rx, line) >= 0}};
            if (row >= 0) {
                o.insert("country", band->item(row, 5)->text());
                o.insert("rule", ruleOf(band->item(row, 4), model.config().highlight));
            }
            print(o);
        }
    }
    return 0;
}
