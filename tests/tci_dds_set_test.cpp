// TCI `dds:<trx>,<hz>;` SET moves the receiver's panadapter centre through
// RadioModel, as the desktop and the automation bridge do, and is answered
// with the centre in force after the model's and the backend's clamps. A radio
// that declares no centre control is written nothing and answered with the
// current centre. The read is unchanged. Socket-free; nothing keys.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/TciClient.h"
#include "core/TciProtocol.h"
#include "core/TciServer.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/PanDisplayRequest.h"
#include "core/backends/RadioCapabilities.h"
#include "core/backends/SliceDelta.h"
#include "models/DaxIqModel.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QHash>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QtGlobal>

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <memory>

namespace AetherSDR {

class TciDdsSetTest {
public:
    static void attach(TciServer& server, TciClient* client, RadioModel& model)
    {
        TciServer::ClientState state;
        state.socket = client;
        state.protocol = new TciProtocol(&model, &server.m_routingState, &server.m_trxMap);
        server.m_clients.append(state);
        QObject::connect(client, &TciClient::textMessageReceived,
                         &server, &TciServer::onTextMessage);
    }
    static qsizetype answersDue(const TciServer& server, const QString& panId)
    {
        return server.m_ddsAnswerDue.value(panId).size();
    }
};

namespace {

// A radio whose pan centre is moved behind the seam. Each centre write is
// recorded; unless `confirmed`, it is echoed at once as the backend's geometry
// report, after the backend's own range clamp.
class CenterBackend final : public IRadioBackend {
public:
    bool connected{false};
    bool declaresCenter{true};
    bool confirmed{false};
    qint64 maximumCenterHz{30'000'000};
    QList<QPair<QString, double>> writes;  // backend pan id, Hz
    QList<PanCenterIntent> intents;        // one per write
    QHash<QString, double> bandwidthMhz;

    RadioCapabilities capabilities() const override
    {
        RadioCapabilities caps;
        if (declaresCenter) {
            caps.panDisplayControl = PanDisplayControl{{PanDisplayField::Geometry},
                                                       {PanGeometryComponent::Center}};
            caps.receivePanCenterControl = ReceivePanRangeControl{
                SliceFrequencyControl::Authority::Engine, 0, maximumCenterHz};
        }
        return caps;
    }
    ReceiveControlPolicy receiveControlPolicy() const override
    {
        return confirmed ? ReceiveControlPolicy::Confirmed : ReceiveControlPolicy::Optimistic;
    }
    bool isConnected() const override { return connected; }
    void setPanCenter(const QString& panId, double hz, PanCenterIntent intent) override
    {
        writes.append({panId, hz});
        intents.append(intent);
        if (!confirmed) {
            report(panId, hz / 1.0e6);
        }
    }
    void report(const QString& panId, double centerMhz)
    {
        emit panCenterBandwidthChanged(panId, centerMhz, bandwidthMhz.value(panId, 0.192));
    }

    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override { connected = false; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setKeying(bool, const TxCoordinator::Operation&,
                   const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

} // namespace
} // namespace AetherSDR

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        ++g_failures;
    }
}

void settle(int ms = 160)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

void dump(const char* who, const QStringList& lines)
{
    for (const QString& line : lines) {
        std::printf("      %s< %s\n", who, qPrintable(line));
    }
}

// Every line the client received that starts with `dds:`.
struct Wire {
    QPointer<TciClient> client{new TciClient};
    QStringList rx;
    Wire()
    {
        client->textSink = [this](const QString& text) {
            rx << text;
            return static_cast<qint64>(text.size());
        };
    }
    ~Wire() { delete client.data(); }
    void send(const char* text) { emit client->textMessageReceived(QString::fromLatin1(text)); }
    QStringList take()
    {
        QStringList out;
        for (const QString& text : rx) {
            for (const QString& part : text.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
                if (part.startsWith(QLatin1String("dds:"))) {
                    out << part + QLatin1Char(';');
                }
            }
        }
        rx.clear();
        return out;
    }
};

QStringList lines(std::initializer_list<const char*> list)
{
    QStringList out;
    for (const char* line : list) {
        out << QString::fromLatin1(line);
    }
    return out;
}

// Two receivers, each on its own pan.
struct Fixture {
    RadioModel model;
    CenterBackend* backend{nullptr};
    const QString pan0{QStringLiteral("stub-pan-0")};
    const QString pan1{QStringLiteral("stub-pan-1")};

    explicit Fixture(bool declaresCenter = true, bool confirmed = false)
    {
        auto owned = std::make_unique<CenterBackend>();
        backend = owned.get();
        backend->declaresCenter = declaresCenter;
        model.setBackendForTest(std::move(owned), QStringLiteral("dds-set-test"));
        backend->report(pan0, 14.1);
        backend->report(pan1, 7.1);
        addSlice(0, pan0, 14.074);
        addSlice(1, pan1, 7.074);
        if (!model.slice(0) || !model.slice(1) || !panOf(0) || !panOf(1) || panOf(0) == panOf(1)) {
            std::fprintf(stderr, "FATAL: the two receivers were not materialised\n");
            std::exit(2);
        }
        backend->connected = true;
        backend->confirmed = confirmed;
    }
    void addSlice(int sliceId, const QString& panId, double mhz)
    {
        SliceDelta slice;
        slice.frequency = mhz;
        slice.panId = panId;
        model.emitBackendSliceChangedForTest(sliceId, slice);
    }
    PanadapterModel* panOf(int sliceId)
    {
        SliceModel* slice = model.slice(sliceId);
        return slice ? model.panadapter(slice->panId()) : nullptr;
    }
};

void parsing()
{
    Fixture f;
    TciServer server(&f.model);
    Wire a;
    TciDdsSetTest::attach(server, a.client, f.model);
    settle();
    a.take();

    a.send("dds:0;");
    check(a.take() == lines({"dds:0,14100000;"}) && f.backend->writes.isEmpty(),
          "the read still answers the pan centre and writes nothing");
    a.send("dds:0,x;dds:0,-5;dds:0,0;dds:0,14000000,1;dds:9,14000000;dds:x,14000000;");
    settle();
    check(a.take().isEmpty() && f.backend->writes.isEmpty(),
          "a malformed, zero or negative set and an unknown trx write nothing and get no answer");
    a.send("dds:0,1000000000001;dds:0,2000000000000;");
    settle();
    check(a.take().isEmpty() && f.backend->writes.isEmpty(),
          "a centre above 1 THz writes nothing and gets no answer");
}

void moves()
{
    Fixture f;
    TciServer server(&f.model);
    Wire a;
    Wire b;
    TciDdsSetTest::attach(server, a.client, f.model);
    TciDdsSetTest::attach(server, b.client, f.model);
    settle();
    a.take();
    b.take();

    a.send("dds:1,7150000;");
    check(f.backend->writes.size() == 1 && f.backend->writes.first().first == f.pan1
              && qRound64(f.backend->writes.first().second) == 7150000,
          "a set on trx 1 reaches the backend for trx 1's pan");
    check(qRound64(f.panOf(1)->centerMhz() * 1.0e6) == 7150000
              && qRound64(f.panOf(0)->centerMhz() * 1.0e6) == 14100000,
          "trx 1's pan centre moved, trx 0's did not");
    check(f.model.slice(1) && qRound64(f.model.slice(1)->frequency() * 1.0e6) == 7074000,
          "the VFO stays where it was");
    // A Drag would retune a VFO-slaved scope (Icom Centre mode); a Range never does.
    check(f.backend->intents == QList<IRadioBackend::PanCenterIntent>{IRadioBackend::PanCenterIntent::Range},
          "the set reaches the backend as a range change, not a drag");
    QStringList heard = a.take();
    check(heard == lines({"dds:1,7150000;"}), "the sender is answered once with the new centre");
    if (heard.size() != 1) {
        dump("a", heard);
    }
    check(b.take() == lines({"dds:1,7150000;"}), "every other client hears the move");

    // RadioModel keeps the low edge at or above 0 Hz: half the 192 kHz span.
    a.send("dds:0,1000;");
    check(a.take() == lines({"dds:0,96000;"}) && b.take() == lines({"dds:0,96000;"}),
          "a centre below half the span is applied, and answered, as half the span");

    // The backend's declared centre range clamps it next.
    a.send("dds:0,900000000;");
    check(!f.backend->writes.isEmpty() && f.backend->writes.last().second == 30'000'000.0
              && a.take() == lines({"dds:0,30000000;"}),
          "a centre above the declared range is applied, and answered, as its top");
    b.take();

    a.send("dds:0,999000000;");
    check(a.take() == lines({"dds:0,30000000;"}) && b.take().isEmpty(),
          "a set the clamps move onto the current centre is answered to the sender only");
    a.send("dds:0,30000000;");
    check(a.take() == lines({"dds:0,30000000;"}) && b.take().isEmpty(),
          "a set to the current centre is answered to the sender only");
}

void noCenterControl()
{
    Fixture f(false);
    TciServer server(&f.model);
    Wire a;
    TciDdsSetTest::attach(server, a.client, f.model);
    settle();
    a.take();

    a.send("dds:0,14200000;");
    settle();
    check(f.backend->writes.isEmpty() && qRound64(f.panOf(0)->centerMhz() * 1.0e6) == 14100000,
          "a radio that declares no centre control is written nothing");
    check(a.take() == lines({"dds:0,14100000;"}), "and the set is answered with the current centre");
}

void confirmedBackend()
{
    Fixture f(true, true);
    TciServer server(&f.model);
    Wire a;
    Wire b;
    TciDdsSetTest::attach(server, a.client, f.model);
    TciDdsSetTest::attach(server, b.client, f.model);
    settle();
    a.take();
    b.take();

    a.send("dds:0,14200000;");
    check(f.backend->writes.size() == 1 && a.take().isEmpty(),
          "on a confirmed backend the set is sent and not answered before its report");
    f.backend->report(f.pan0, 14.15);
    check(a.take() == lines({"dds:0,14150000;"}) && b.take() == lines({"dds:0,14150000;"}),
          "the report is the answer, with the centre the radio took");

    a.send("dds:0,14300000;");
    f.backend->report(f.pan0, 14.15);
    check(a.take() == lines({"dds:0,14150000;"}) && b.take().isEmpty(),
          "a report that leaves the centre in place answers the sender only");

    // A centre no backend can take is refused before it is queued (#7770 review).
    // The queue is keyed by the model's pan id, not the backend's.
    const QString modelPan0 = f.panOf(0)->panId();
    const qsizetype writesBefore = f.backend->writes.size();
    for (int i = 0; i < 5; ++i) {
        a.send("dds:0,2000000000000;");
    }
    settle();
    check(f.backend->writes.size() == writesBefore && a.take().isEmpty()
              && TciDdsSetTest::answersDue(server, modelPan0) == 0,
          "on a confirmed backend an out-of-range set writes nothing and queues nothing");

    // Repeated sets the radio has not reported yet wait on one entry per client.
    a.send("dds:0,14400000;");
    a.send("dds:0,14500000;");
    a.send("dds:0,14600000;");
    check(TciDdsSetTest::answersDue(server, modelPan0) == 1,
          "repeated unreported sets from one client queue one answer");
    f.backend->report(f.pan0, 14.15);
    check(a.take() == lines({"dds:0,14150000;"}) && b.take().isEmpty()
              && TciDdsSetTest::answersDue(server, modelPan0) == 0,
          "the report answers that client once and drains the queue");
}

void realBackends()
{
    const struct {
        const char* family;
        bool center;
    } cases[] = {{"hl2", true}, {"flex", true}, {"sim", true}};
    for (const auto& c : cases) {
        RadioModel model;
        IRadioBackend* backend = model.rebuildBackendForTest(QString::fromLatin1(c.family))
            ? model.backend() : nullptr;
        const auto control = backend ? backend->capabilities().panDisplayControl : std::nullopt;
        const bool center = control && control->supports(PanDisplayField::Geometry)
            && control->geometry.contains(PanGeometryComponent::Center);
        std::printf("      %s: built=%d center=%d\n", c.family, backend != nullptr, center);
        check(backend && center == c.center, "the real backend declares the centre control dds sets");
    }
}

} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestSettingsProfile settingsProfile(QStringLiteral("aether-tci-dds-set-test"));
    DaxIqModel::setPactlRunnerForTest([](const QStringList&) { return quint32{0}; });
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    check(settingsProfile.isValid(), "isolated settings profile");
    parsing();
    moves();
    noCenterControl();
    confirmedBackend();
    realBackends();

    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
