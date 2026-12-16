// TCI rx_volume in the spec form (TCI v2.0): `rx_volume:trx,channel,dB;` with
// dB -60..0, and `rx_volume:trx,channel;` as the read. The slice's audio gain
// used to be set from the CHANNEL argument, so every spec SET muted the slice
// and every read answered in percent. The older `rx_volume:trx,N;` percent
// form is still taken where N cannot be a channel.
//
// Socket-free: an injected stub backend and TciProtocol driven by command
// text. Nothing is keyed.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/TciProtocol.h"
#include "core/backends/IRadioBackend.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QEvent>
#include <QStringList>

#include <cstdio>
#include <memory>
#include <utility>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) {
        ++g_failed;
    }
}

class StubBackend final : public IRadioBackend
{
public:
    RadioCapabilities capabilities() const override { return {}; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    bool isConnected() const override { return true; }
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&,
                   const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

struct Fixture {
    RadioModel radio;
    StubBackend* backend{nullptr};
    SliceModel* slice{nullptr};

    Fixture()
    {
        auto owned = std::make_unique<StubBackend>();
        backend = owned.get();
        radio.setBackendForTest(std::move(owned), QStringLiteral("tci-rx-volume-test"));
        const QString pan = QStringLiteral("tci-rx-volume/pan0");
        emit backend->panCenterBandwidthChanged(pan, 14.2, 0.1);
        SliceDelta delta;
        delta.panId = pan;
        delta.frequency = 14.2;
        delta.mode = QStringLiteral("USB");
        delta.filterLow = 100;
        delta.filterHigh = 2900;
        delta.inUse = true;
        emit backend->sliceChanged(0, delta);
        slice = radio.slice(0);
        if (!slice) {
            std::fprintf(stderr, "FATAL: the slice was not materialised\n");
            std::exit(2);
        }
    }

    // A second slice on the same pan that holds TX, as in a split.
    SliceModel* addTxSlice()
    {
        SliceDelta delta;
        delta.panId = QStringLiteral("tci-rx-volume/pan0");
        delta.frequency = 14.25;
        delta.mode = QStringLiteral("USB");
        delta.filterLow = 100;
        delta.filterHigh = 2900;
        delta.inUse = true;
        delta.txSlice = true;
        emit backend->sliceChanged(1, delta);
        SliceModel* tx = radio.slice(1);
        if (!tx || !tx->isTxSlice()) {
            std::fprintf(stderr, "FATAL: the TX slice was not materialised\n");
            std::exit(2);
        }
        return tx;
    }

    // SETs reach the slice through a queued call.
    QString send(TciProtocol& tci, const QString& cmd)
    {
        const QString reply = tci.handleCommand(cmd);
        QCoreApplication::processEvents();
        return reply;
    }
};

void testSpecSetIsDecibels()
{
    Fixture f;
    TciProtocol tci(&f.radio);

    f.send(tci, QStringLiteral("rx_volume:0,0,-12"));
    check(qRound(f.slice->audioGain()) == 25,
          "rx_volume:0,0,-12 sets the slice to 25 % (-12 dB), not to the channel");
    check(tci.pendingNotification() == QStringLiteral("rx_volume:0,0,-12;"),
          "the SET is echoed in the spec form, in dB");

    f.send(tci, QStringLiteral("rx_volume:0,0,0"));
    check(qRound(f.slice->audioGain()) == 100, "rx_volume:0,0,0 is full volume");

    f.send(tci, QStringLiteral("rx_volume:0,1,-60"));
    check(qRound(f.slice->audioGain()) == 0, "rx_volume:0,1,-60 is silence, on channel 1 too");
    check(tci.pendingNotification() == QStringLiteral("rx_volume:0,1,-60;"),
          "a channel 1 SET is echoed on channel 1");
}

void testSpecGetAnswersDecibels()
{
    Fixture f;
    TciProtocol tci(&f.radio);
    f.send(tci, QStringLiteral("rx_volume:0,0,-6"));
    const float before = f.slice->audioGain();

    check(f.send(tci, QStringLiteral("rx_volume:0,0")) == QStringLiteral("rx_volume:0,0,-6;"),
          "rx_volume:0,0 reads channel 0 in dB");
    check(f.send(tci, QStringLiteral("rx_volume:0,1")) == QStringLiteral("rx_volume:0,1,-6;"),
          "rx_volume:0,1 reads channel 1; with no other TX slice that is the same slice");
    check(f.send(tci, QStringLiteral("rx_volume:0")) == QStringLiteral("rx_volume:0,0,-6;"),
          "rx_volume:0 reads channel 0");
    check(f.slice->audioGain() == before, "a read leaves the gain alone");
}

// Channel 1 is the route's TX slice (tci-receivers.md rule 5). With TX on a
// second slice, a channel 1 SET or GET must reach that slice, not trx 0's.
void testChannelOneIsTheTxSlice()
{
    Fixture f;
    SliceModel* tx = f.addTxSlice();
    TciProtocol tci(&f.radio);
    f.send(tci, QStringLiteral("rx_volume:0,0,0"));
    f.send(tci, QStringLiteral("rx_volume:0,1,-6"));

    f.send(tci, QStringLiteral("rx_volume:0,1,-20"));
    check(qRound(tx->audioGain()) == 10,
          "rx_volume:0,1,-20 moves the TX slice to 10 %");
    check(qRound(f.slice->audioGain()) == 100,
          "rx_volume:0,1,-20 leaves the receiver's slice alone");
    check(f.send(tci, QStringLiteral("rx_volume:0,1")) == QStringLiteral("rx_volume:0,1,-20;"),
          "rx_volume:0,1 reads the TX slice");
    check(f.send(tci, QStringLiteral("rx_volume:0,0")) == QStringLiteral("rx_volume:0,0,0;"),
          "rx_volume:0,0 still reads the receiver's slice");
}

void testLegacyPercentStillSets()
{
    Fixture f;
    TciProtocol tci(&f.radio);
    f.send(tci, QStringLiteral("rx_volume:0,50"));
    check(qRound(f.slice->audioGain()) == 50,
          "legacy rx_volume:0,50 still sets 50 %");
    check(tci.pendingNotification() == QStringLiteral("rx_volume:0,0,-6;"),
          "the legacy SET is echoed in the spec form");
}

void testMalformedIsDropped()
{
    Fixture f;
    TciProtocol tci(&f.radio);
    f.send(tci, QStringLiteral("rx_volume:0,0,-20"));
    const float before = f.slice->audioGain();

    check(f.send(tci, QStringLiteral("rx_volume:0,2,-6")).isEmpty()
              && f.slice->audioGain() == before,
          "channel 2 is refused");
    check(f.send(tci, QStringLiteral("rx_volume:0,0,")).isEmpty()
              && f.slice->audioGain() == before,
          "an empty dB value is refused, not read as 0 dB");
    check(f.send(tci, QStringLiteral("rx_volume:0,-6")).isEmpty()
              && f.slice->audioGain() == before,
          "a negative second argument is neither a channel nor a percent");
    // An unknown receiver NUMBER falls back to the first slice on purpose
    // (tci-receivers.md rule 3), as for every command; only a non-number is
    // refused.
    check(f.send(tci, QStringLiteral("rx_volume:x,0,-6")).isEmpty()
              && f.slice->audioGain() == before,
          "a receiver that is not a number is refused");
}

void testReceiverValidation()
{
    Fixture f;
    TciProtocol tci(&f.radio);
    const auto applyToSlice = [&f, &tci](const QString& command) {
        const QString response = tci.handleCommand(command);
        QCoreApplication::sendPostedEvents(f.slice, QEvent::MetaCall);
        return response;
    };

    f.slice->setAudioMute(false);
    applyToSlice(QStringLiteral("rx_mute:0,true"));
    check(f.slice->audioMute() && tci.pendingNotification() == QStringLiteral("rx_mute:0,true;"),
          "a valid receiver mute applies to the named slice and notifies");

    applyToSlice(QStringLiteral("modulation:0,lsb"));
    check(f.slice->mode() == QStringLiteral("LSB")
              && tci.pendingNotification() == QStringLiteral("modulation:0,lsb;"),
          "a valid receiver mode applies to the named slice and notifies");

    applyToSlice(QStringLiteral("rx_filter_band:0,-2500,-250"));
    check(f.slice->filterLow() == -2500 && f.slice->filterHigh() == -250
              && tci.pendingNotification() == QStringLiteral("rx_filter_band:0,-2500,-250;"),
          "a valid receiver filter applies both cuts and notifies");

    const QStringList invalidCommands{
        QStringLiteral("mute"),
        QStringLiteral("mute:,false"),
        QStringLiteral("mute:receiver,false"),
        QStringLiteral("mute:0x1,false"),
        QStringLiteral("rx_mute"),
        QStringLiteral("rx_mute:,false"),
        QStringLiteral("rx_mute:receiver,false"),
        QStringLiteral("rx_mute:0x1,false"),
        QStringLiteral("rx_volume"),
        QStringLiteral("modulation:receiver,usb"),
        QStringLiteral("rx_filter_band:0,,2800"),
        QStringLiteral("rx_filter_band:0,-2200,"),
    };
    for (const QString& command : invalidCommands) {
        const QString response = applyToSlice(command);
        const QString notification = tci.pendingNotification();
        const QString message = QStringLiteral("%1 leaves the receive state and notifications alone").arg(command);
        check(response.isEmpty() && notification.isEmpty() && f.slice->audioMute()
                  && f.slice->mode() == QStringLiteral("LSB")
                  && f.slice->filterLow() == -2500 && f.slice->filterHigh() == -250,
              qPrintable(message));
    }
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aether-tci-rx-volume-test"));
    QCoreApplication app(argc, argv);
    check(profile.isValid(), "isolated settings profile is available");
    AppSettings::instance().load();

    testSpecSetIsDecibels();
    testSpecGetAnswersDecibels();
    testChannelOneIsTheTxSlice();
    testLegacyPercentStillSets();
    testMalformedIsDropped();
    testReceiverValidation();

    std::printf("%s\n", g_failed == 0 ? "ALL PASSED" : "FAILURES");
    return g_failed == 0 ? 0 : 1;
}
