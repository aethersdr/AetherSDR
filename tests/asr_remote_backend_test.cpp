#include "UpdateTestNetwork.h"
#include "asr/RemoteAsrBackend.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QEvent>
#include <QIODevice>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QUrl>
#include <QtEndian>
#include <QtTest>

#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace AetherSDR {
class RemoteAsrBackendTestAccess
{
public:
    static void setNetwork(RemoteAsrBackend& backend, std::unique_ptr<QNetworkAccessManager> network)
    {
        backend.m_nam = std::move(network);
    }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {
class TranscriptionNetwork final : public QNetworkAccessManager
{
public:
    int requests = 0;
    int aborted = 0;
    Operation operation = UnknownOperation;
    QNetworkRequest request;
    QByteArray upload;
    QByteArray response;
    QNetworkReply::NetworkError error = QNetworkReply::NoError;
    bool holdReply = false;
    QPointer<HeldReply> lastReply;

protected:
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& outgoing,
                                 QIODevice* data) override
    {
        ++requests;
        operation = op;
        request = outgoing;
        upload = data ? data->readAll() : QByteArray{};
        auto owned = std::make_unique<HeldReply>(outgoing, this);
        HeldReply* reply = owned.get();
        lastReply = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            if (reply->error() == QNetworkReply::OperationCanceledError) {
                ++aborted;
            }
        });
        if (!holdReply) {
            QMetaObject::invokeMethod(reply, [this, reply] {
                if (error == QNetworkReply::NoError) {
                    reply->finishWithBody(response);
                } else {
                    reply->finishWithError(error);
                }
            }, Qt::QueuedConnection);
        }
        return owned.release();
    }
};

RemoteAsrConfig transcriptionConfig()
{
    RemoteAsrConfig config;
    config.url = QStringLiteral("https://transcription.invalid/v1/audio/transcriptions");
    config.timeoutMs = 1000;
    return config;
}

struct Fixture {
    RemoteAsrBackend backend;
    TranscriptionNetwork* network = nullptr;

    explicit Fixture(RemoteAsrConfig config = transcriptionConfig())
        : backend(std::move(config))
    {
        auto owned = std::make_unique<TranscriptionNetwork>();
        network = owned.get();
        RemoteAsrBackendTestAccess::setNetwork(backend, std::move(owned));
    }
};
} // namespace

class RemoteAsrBackendTest : public QObject
{
    Q_OBJECT

private slots:
    void encodesMonoPcmWithClipping();
    void postsMultipartAndParsesSegments();
    void omitsEmptyOptionalFields();
    void reportsInvalidResponsesAndNetworkError();
    void abortsAndReleasesTimedOutReply();
    void skipsUnavailableAndEmptyRequests();
};

void RemoteAsrBackendTest::encodesMonoPcmWithClipping()
{
    const QByteArray wav = RemoteAsrBackend::encodeWav16({-1.5f, -0.5f, 0.0f, 0.5f, 1.5f});
    QCOMPARE(wav.size(), qsizetype{54});
    QCOMPARE(wav.first(4), QByteArrayLiteral("RIFF"));
    QCOMPARE(wav.mid(8, 8), QByteArrayLiteral("WAVEfmt "));
    QCOMPARE(wav.mid(36, 4), QByteArrayLiteral("data"));
    QCOMPARE(qFromLittleEndian<quint32>(wav.constData() + 4), 46u);
    QCOMPARE(qFromLittleEndian<quint16>(wav.constData() + 20), quint16{1});
    QCOMPARE(qFromLittleEndian<quint16>(wav.constData() + 22), quint16{1});
    QCOMPARE(qFromLittleEndian<quint32>(wav.constData() + 24), 16000u);
    QCOMPARE(qFromLittleEndian<quint32>(wav.constData() + 28), 32000u);
    QCOMPARE(qFromLittleEndian<quint16>(wav.constData() + 32), quint16{2});
    QCOMPARE(qFromLittleEndian<quint16>(wav.constData() + 34), quint16{16});
    QCOMPARE(qFromLittleEndian<quint32>(wav.constData() + 40), 10u);
    const std::vector<qint16> expected{-32767, -16384, 0, 16384, 32767};
    for (qsizetype i = 0; i < static_cast<qsizetype>(expected.size()); ++i) {
        QCOMPARE(qFromLittleEndian<qint16>(wav.constData() + 44 + i * 2), expected.at(i));
    }
}

void RemoteAsrBackendTest::postsMultipartAndParsesSegments()
{
    RemoteAsrConfig config = transcriptionConfig();
    config.apiKey = QStringLiteral("fixture-key");
    config.model = QStringLiteral("fixture-model");
    config.language = QStringLiteral("de");
    Fixture fixture(config);
    fixture.network->response = R"({"text":"  hello world  ","segments":[{"avg_logprob":-0.2},{},{"avg_logprob":-0.6}]})";

    QString error;
    QVERIFY(fixture.backend.load({}, &error));
    const std::vector<float> pcm{0.125f, -0.25f, 0.5f};
    const AsrTranscript transcript = fixture.backend.transcribe(pcm, &error);
    QVERIFY(error.isEmpty());
    QCOMPARE(transcript.text, QStringLiteral("hello world"));
    QCOMPARE(transcript.confidence, std::exp(-0.4f));

    const TranscriptionNetwork& network = *fixture.network;
    QCOMPARE(network.requests, 1);
    QCOMPARE(network.operation, QNetworkAccessManager::PostOperation);
    QCOMPARE(network.request.url(), QUrl(config.url));
    QCOMPARE(network.request.rawHeader("Authorization"), QByteArrayLiteral("Bearer fixture-key"));
    const QByteArray contentType = network.request.rawHeader("Content-Type");
    const QByteArray prefix = "multipart/form-data; boundary=";
    QVERIFY(contentType.startsWith(prefix));
    QByteArray boundary = contentType.sliced(prefix.size());
    if (boundary.startsWith('"') && boundary.endsWith('"')) {
        boundary = boundary.sliced(1, boundary.size() - 2);
    }
    QVERIFY(!boundary.isEmpty());
    QVERIFY(network.upload.startsWith("--" + boundary + "\r\n"));
    QVERIFY(network.upload.endsWith("--" + boundary + "--\r\n"));

    const qsizetype wavPart = network.upload.indexOf("name=\"file\"; filename=\"audio.wav\"");
    QVERIFY(wavPart >= 0);
    const qsizetype endHeaders = network.upload.indexOf("\r\n\r\n", wavPart);
    QVERIFY(endHeaders >= 0);
    QVERIFY(network.upload.first(endHeaders).toLower().contains("content-type: audio/wav"));
    const qsizetype wavStart = endHeaders + 4;
    const qsizetype wavEnd = network.upload.indexOf("\r\n--" + boundary, wavStart);
    QVERIFY(wavEnd >= wavStart);
    QCOMPARE(network.upload.sliced(wavStart, wavEnd - wavStart), RemoteAsrBackend::encodeWav16(pcm));
    QVERIFY(network.upload.contains("name=\"model\"\r\n\r\nfixture-model\r\n"));
    QVERIFY(network.upload.contains("name=\"language\"\r\n\r\nde\r\n"));
    QVERIFY(network.upload.contains("name=\"response_format\"\r\n\r\nverbose_json\r\n"));
}

void RemoteAsrBackendTest::omitsEmptyOptionalFields()
{
    RemoteAsrConfig config = transcriptionConfig();
    config.language.clear();
    Fixture fixture(config);
    fixture.network->response = R"({"text":"speech"})";

    QVERIFY(fixture.backend.load({}, nullptr));
    const AsrTranscript transcript = fixture.backend.transcribe({0.5f}, nullptr);
    QCOMPARE(transcript.text, QStringLiteral("speech"));
    QCOMPARE(transcript.confidence, 1.0f);
    QVERIFY(!fixture.network->request.hasRawHeader("Authorization"));
    QVERIFY(!fixture.network->upload.contains("name=\"language\""));
}

void RemoteAsrBackendTest::reportsInvalidResponsesAndNetworkError()
{
    Fixture fixture;
    QVERIFY(fixture.backend.load({}, nullptr));
    for (const QByteArray& response : {QByteArrayLiteral("not JSON"), QByteArrayLiteral("[]")}) {
        fixture.network->response = response;
        QString error;
        QVERIFY(fixture.backend.transcribe({0.5f}, &error).text.isEmpty());
        QCOMPARE(error, QStringLiteral("Remote ASR returned an unparseable response."));
    }

    fixture.network->error = QNetworkReply::ConnectionRefusedError;
    QString error;
    QVERIFY(fixture.backend.transcribe({0.5f}, &error).text.isEmpty());
    QVERIFY(error.contains(QStringLiteral("test transport failure")));
    QCOMPARE(fixture.network->requests, 3);
    QCOMPARE(fixture.network->aborted, 0);
}

void RemoteAsrBackendTest::abortsAndReleasesTimedOutReply()
{
    RemoteAsrConfig config = transcriptionConfig();
    config.timeoutMs = 0;
    Fixture fixture(config);
    fixture.network->holdReply = true;
    QVERIFY(fixture.backend.load({}, nullptr));

    QString error;
    QVERIFY(fixture.backend.transcribe({0.5f}, &error).text.isEmpty());
    QCOMPARE(error, QStringLiteral("Remote ASR request timed out."));
    QCOMPARE(fixture.network->requests, 1);
    QCOMPARE(fixture.network->aborted, 1);
    QVERIFY(fixture.network->lastReply);
    QCoreApplication::sendPostedEvents(fixture.network->lastReply, QEvent::DeferredDelete);
    QVERIFY(fixture.network->lastReply.isNull());
}

void RemoteAsrBackendTest::skipsUnavailableAndEmptyRequests()
{
    Fixture unconfigured(RemoteAsrConfig{});
    QString error;
    QVERIFY(!unconfigured.backend.load({}, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!unconfigured.backend.isLoaded());
    QCOMPARE(unconfigured.network->requests, 0);

    Fixture configured;
    QVERIFY(configured.backend.load({}, nullptr));
    QVERIFY(configured.backend.transcribe({}, nullptr).text.isEmpty());
    configured.backend.unload();
    error.clear();
    QVERIFY(configured.backend.transcribe({0.5f}, &error).text.isEmpty());
    QVERIFY(!error.isEmpty());
    QCOMPARE(configured.network->requests, 0);
}

QTEST_GUILESS_MAIN(RemoteAsrBackendTest)

#include "asr_remote_backend_test.moc"
