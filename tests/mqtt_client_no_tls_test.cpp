#include "TestSettingsProfile.h"
#include "core/MqttClient.h"

#include <mosquitto.h>
#include <QCoreApplication>
#include <QEvent>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

#include <cstdio>
#include <thread>

struct mosquitto {
    void* context{nullptr};
    LIBMOSQ_CB_connect connectCallback{nullptr};
    LIBMOSQ_CB_message messageCallback{nullptr};
};

namespace {
mosquitto transport;
int created = 0;
int destroyed = 0;
int credentials = 0;
int attempts = 0;
int failures = 0;
int connectResult = MOSQ_ERR_SUCCESS;

void expect(bool condition, const char* label)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", label);
        ++failures;
    }
}
} // namespace

int mosquitto_lib_init() { return MOSQ_ERR_SUCCESS; }

mosquitto* mosquitto_new(const char*, bool, void* context)
{
    ++created;
    transport = {context};
    return &transport;
}

void mosquitto_destroy(mosquitto*) { ++destroyed; }

void mosquitto_connect_callback_set(mosquitto* handle, LIBMOSQ_CB_connect callback)
{
    handle->connectCallback = callback;
}

void mosquitto_message_callback_set(mosquitto* handle, LIBMOSQ_CB_message callback)
{
    handle->messageCallback = callback;
}

int mosquitto_username_pw_set(mosquitto*, const char*, const char* password)
{
    if (password) {
        ++credentials;
    }
    return MOSQ_ERR_SUCCESS;
}

int mosquitto_connect_async(mosquitto*, const char*, int, int)
{
    ++attempts;
    return connectResult;
}

void mosquitto_disconnect_callback_set(mosquitto*, LIBMOSQ_CB_disconnect) {}
const char* mosquitto_strerror(int) { return "test transport error"; }
const char* mosquitto_connack_string(int) { return "test connection error"; }
int mosquitto_disconnect(mosquitto*) { return MOSQ_ERR_SUCCESS; }
int mosquitto_loop(mosquitto*, int, int) { return MOSQ_ERR_SUCCESS; }
int mosquitto_loop_start(mosquitto*) { return MOSQ_ERR_SUCCESS; }
int mosquitto_loop_stop(mosquitto*, bool) { return MOSQ_ERR_SUCCESS; }
int mosquitto_subscribe(mosquitto*, int*, const char*, int) { return MOSQ_ERR_SUCCESS; }
int mosquitto_unsubscribe(mosquitto*, int*, const char*) { return MOSQ_ERR_SUCCESS; }
int mosquitto_publish(mosquitto*, int*, const char*, int, const void*, int, bool)
{
    return MOSQ_ERR_SUCCESS;
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-mqtt-no-tls-test"));
    if (!profile.isValid()) {
        return 1;
    }
    QCoreApplication app(argc, argv);
    AetherSDR::MqttClient client;
    QSignalSpy errors(&client, &AetherSDR::MqttClient::connectionError);
    QSignalSpy connected(&client, &AetherSDR::MqttClient::connected);
    QSignalSpy messages(&client, &AetherSDR::MqttClient::messageReceived);
    const QString host = QStringLiteral("broker.example");
    const QString user = QStringLiteral("test-user");
    const QString password = QStringLiteral("test-password");
    const QString unavailable = QStringLiteral("MQTT TLS is unavailable in this build");

    client.connectToBroker(host, 8883, user, password, true);
    expect(created == 0 && credentials == 0 && attempts == 0,
           "TLS without support refuses before creating a transport or supplying credentials");
    expect(errors.count() == 1 && errors.value(0).value(0).toString() == unavailable,
           "TLS refusal names the missing support");

    client.connectToBroker(host, 1883, user, password);
    expect(created == 1 && attempts == 1 && credentials == 1,
           "explicit plaintext still configures and uses the transport");
    if (!transport.connectCallback || !transport.messageCallback) {
        return 1;
    }
    transport.connectCallback(&transport, transport.context, 0);
    expect(client.isConnected() && connected.count() == 1, "plaintext session reported connected");

    const auto queueCallbacks = [] {
        char topic[] = "station/test";
        char payload[] = "sample";
        const mosquitto_message message{1, topic, payload, 6, 0, false};
        transport.connectCallback(&transport, transport.context, 0);
        transport.messageCallback(&transport, transport.context, &message);
    };
    std::thread pending(queueCallbacks);
    pending.join();
    client.connectToBroker(host, 8883, user, password, true);
    QCoreApplication::sendPostedEvents(&client, QEvent::MetaCall);
    expect(destroyed == 1 && attempts == 1 && credentials == 1,
           "requesting unavailable TLS tears down plaintext without another attempt");
    expect(!client.isConnected() && connected.count() == 1 && messages.isEmpty(),
           "queued callbacks from the retired transport cannot restore old state");
    expect(errors.count() == 2 && errors.last().value(0).toString() == unavailable,
           "TLS refusal reports one error during a transport replacement");

    client.connectToBroker(host, 1883, user, password);
    std::thread beforeOff(queueCallbacks);
    beforeOff.join();
    client.disconnect();
    QCoreApplication::sendPostedEvents(&client, QEvent::MetaCall);
    expect(!client.isConnected() && connected.count() == 1 && messages.isEmpty(),
           "Off retires queued connection and message callbacks");

    connectResult = MOSQ_ERR_EAI;
    auto* reconnect = client.findChild<QTimer*>(QStringLiteral("reconnectTimer"));
    expect(reconnect != nullptr, "the reconnect timer is reachable by name");
    for (int failed = 1; reconnect && failed <= 40; ++failed) {
        client.connectToBroker(host, 1883, user, password);
        // 5, 10, 20, 40 s, then 60 s for every later failure.
        const int wanted = failed <= 4 ? 5000 << (failed - 1) : 60000;
        if (!reconnect->isActive() || reconnect->interval() != wanted) {
            std::fprintf(stderr, "failed connect %d: reconnect in %d ms (active %d), wanted %d ms\n",
                         failed, reconnect->interval(), int(reconnect->isActive()), wanted);
            expect(false, "repeated connect failures back off to a 60 s reconnect wait");
            break;
        }
        const int before = attempts;
        QTest::qWait(20);
        if (attempts != before) {
            std::fprintf(stderr, "retried at once after %d failed connects\n", failed);
            expect(false, "repeated connect failures keep the reconnect delay");
            break;
        }
    }
    client.disconnect();

    return failures == 0 ? 0 : 1;
}
