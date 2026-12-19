// The Configure windows of the receivers on the radio (FT8, WSPR) and their
// shared DAX CHANNEL chooser: the list follows the radio's channel count; a
// saved channel the radio doesn't have is flagged and kept through Apply; a
// channel another receiver holds is labeled with it; the FT8 window names the
// channel its receiver actually uses; and both windows close when the radio
// session ends. Socket-free: the demo radio connects in process and has no
// network address, so neither window contacts a receiver.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/Ft8Agent.h"
#include "core/Ft8AgentClient.h"
#include "core/WsprAgent.h"
#include "core/backends/sim/SimBackend.h"
#include "gui/Ft8ConfigureWindow.h"
#include "gui/ReceiverDaxCombo.h"
#include "gui/WsprConfigureWindow.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QStringList>

#include <cstdio>

namespace AetherSDR {

struct ReceiverConfigureWindowTestAccess {
    static ReceiverDaxCombo* dax(Ft8ConfigureWindow& w) { return w.m_daxCombo; }
    static ReceiverDaxCombo* dax(WsprConfigureWindow& w) { return w.m_daxCombo; }
    static void show(Ft8ConfigureWindow& w, const Ft8Config& c) { w.showConfig(c, false); }
    static void show(WsprConfigureWindow& w, const WsprConfig& c) { w.showConfig(c, false); }
    static void status(Ft8ConfigureWindow& w, const Ft8Status& s) { w.showStatus(s); }
    static Ft8Config collect(const Ft8ConfigureWindow& w) { return w.collect(); }
    static WsprConfig collect(const WsprConfigureWindow& w) { return w.collect(); }
    static QComboBox* band(Ft8ConfigureWindow& w) { return w.m_bandCombo; }
    static QLabel* daxBound(Ft8ConfigureWindow& w) { return w.m_daxBoundLabel; }
    static QPushButton* apply(WsprConfigureWindow& w) { return w.m_applyButton; }
    static void setBusy(Ft8ConfigureWindow& w) { w.m_busy = true; }
    static void setTokenSaving(Ft8ConfigureWindow& w, bool saving) { w.m_tokenSaving = saving; }
    static Ft8AgentClient* client(Ft8ConfigureWindow& w) { return w.m_client; }
    static void startUpdate(WsprConfigureWindow& w) { w.m_restore = w.m_loaded; }
    static void endUpdate(WsprConfigureWindow& w, const QString& tone) { w.endUpdate(QStringLiteral("done"), tone); }
};

}  // namespace AetherSDR

using namespace AetherSDR;
using Access = ReceiverConfigureWindowTestAccess;

namespace {

int g_failures = 0;

void check(bool ok, const char* name)
{
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", name);
    g_failures += !ok;
}

template <typename Predicate>
bool pumpUntil(Predicate done, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return done();
}

QStringList texts(const QComboBox* combo)
{
    QStringList out;
    for (int i = 0; i < combo->count(); ++i) {
        out << combo->itemText(i);
    }
    return out;
}

RadioInfo demoRadio()
{
    RadioInfo demo;
    demo.family = SimBackend::familyName();
    demo.serial = SimBackend::demoSerial();
    demo.model = SimBackend::demoModelName();
    return demo;
}

// The demo radio has one slice, so one DAX channel.
bool connectDemo(RadioModel& radio)
{
    radio.connectToRadio(demoRadio());
    return pumpUntil([&] { return radio.isConnected(); }) && radio.maxSlices() == 1;
}

void destroyClosed()
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void chooserKeepsTheSavedChannel()
{
    ReceiverDaxCombo combo(QStringLiteral("Base."));
    combo.fill({1}, 3, 3, {});
    check(combo.currentIndex() == -1 && combo.channel(3) == 3,
          "a saved channel not offered leaves nothing selected and is kept");
    // Clearing the placeholder with nothing selected selects the first entry
    // in QComboBox; the chooser must not let that become the selection.
    combo.fill({1, 2, 3, 4}, 3, 3, {});
    check(combo.currentData().toInt() == 3 && combo.channel(3) == 3,
          "when the radio offers it again, the saved channel is selected, not the first");
    combo.setCurrentIndex(combo.findData(2));
    combo.fill({1, 2}, 3, 3, {});
    check(combo.currentData().toInt() == 2, "a selection still offered survives a rebuild");
    combo.fill({1, 2, 3, 4}, 3, 3, [](int channel) {
        return channel == 4 ? QStringLiteral("WSPR receiver")
             : channel == 3 ? QStringLiteral("FT8 receiver")
                            : QString();
    });
    check(texts(&combo) == QStringList({"1", "2", "3", "4 (WSPR receiver)"}),
          "a channel another receiver holds is labeled with it, the receiver's own is not");
    check(combo.currentData().toInt() == 2, "relabeling keeps the selection");
}

void ft8OnAOneChannelRadio()
{
    RadioModel radio;
    // Built before the connect, as the demo then reports no serial and the
    // admin-token lookup reads nothing.
    Ft8ConfigureWindow window(&radio);
    ReceiverDaxCombo* dax = Access::dax(window);
    check(dax->currentIndex() == -1 && !dax->isEnabled()
              && dax->placeholderText() == QStringLiteral("Not read from the receiver yet"),
          "FT8: before the settings are read the chooser is empty, disabled and says why");
    check(connectDemo(radio), "the demo radio connects in process with one DAX channel");

    Ft8Config saved;
    saved.daxChannel = 3;
    Access::show(window, saved);
    check(texts(dax) == QStringList({"1"}), "FT8: only the radio's channel is offered");
    check(dax->currentIndex() == -1
              && dax->placeholderText() == QStringLiteral("Saved channel 3 is unavailable")
              && dax->toolTip() == dax->placeholderText()
              && dax->accessibleDescription().startsWith(QStringLiteral("Saved channel 3 is unavailable. "))
              && dax->accessibleDescription().contains(QStringLiteral("the WSPR receiver starts on 4")),
          "FT8: the saved channel is flagged in the placeholder, tooltip and accessible description");
    check(Access::collect(window).daxChannel == 3, "FT8: Apply keeps the saved channel");
    Access::band(window)->setCurrentIndex(Access::band(window)->findData(QStringLiteral("30m")));
    emit radio.infoChanged();
    check(Access::collect(window).daxChannel == 3 && Access::collect(window).band == QStringLiteral("30m"),
          "FT8: through an unrelated edit and a refresh, Apply still keeps it");

    Ft8Status st;
    st.audio = true;
    st.daxChannelBound = 1;
    Access::status(window, st);
    check(Access::daxBound(window)->isVisibleTo(&window)
              && Access::daxBound(window)->text()
                     == QStringLiteral("Receiving on DAX channel 1. The radio refused channel 3."),
          "FT8: the status names the channel in use and the refusal, before any cycle is decoded");
    check(texts(dax) == QStringList({"1"}), "FT8: its own channel is not labeled as held");

    dax->setCurrentIndex(0);
    check(Access::collect(window).daxChannel == 1 && dax->toolTip().isEmpty()
              && !dax->accessibleDescription().startsWith(QStringLiteral("Saved channel")),
          "FT8: a selection replaces it, and the notice goes with the empty selection");

    st.daxChannelBound = -1;
    Access::status(window, st);
    check(!Access::daxBound(window)->isVisibleTo(&window), "FT8: with the channel unknown, no line");
    radio.disconnectFromRadio();
}

void ft8ChannelStillBeingApplied()
{
    Ft8ConfigureWindow window(nullptr);
    Ft8Config saved;
    saved.daxChannel = 3;
    Access::show(window, saved);
    Ft8Status st;
    st.audio = true;
    st.daxChannelBound = 2;
    Access::status(window, st);
    check(Access::daxBound(window)->text() == QStringLiteral("Receiving on DAX channel 2, not the saved 3."),
          "FT8: a saved channel the radio has isn't called refused");
    st.daxChannelBound = 3;
    Access::status(window, st);
    check(!Access::daxBound(window)->isVisibleTo(&window), "FT8: on the saved channel, no line");
}

void heldChannelLabeled()
{
    RadioModel radio;
    Ft8ConfigureWindow window(&radio);
    check(connectDemo(radio), "the demo radio connects again");
    check(pumpUntil([&] { return !radio.slices().isEmpty(); }), "the demo radio has its slice");
    if (radio.slices().isEmpty()) {
        return;
    }
    SliceModel* slice = radio.slices().first();
    slice->setDaxChannel(1);
    radio.reserveSlice(slice->sliceId(), QStringLiteral("WSPR receiver"));
    check(texts(Access::dax(window)) == QStringList({"1 (WSPR receiver)"}),
          "FT8: the radio's channel held by the WSPR receiver is labeled with it");
    radio.disconnectFromRadio();
}

void ownChannelThroughAnAudioGap()
{
    RadioModel radio;
    Ft8ConfigureWindow window(&radio);
    check(connectDemo(radio) && pumpUntil([&] { return !radio.slices().isEmpty(); }),
          "the demo radio connects with its slice for the FT8 receiver");
    if (radio.slices().isEmpty()) {
        return;
    }
    SliceModel* slice = radio.slices().first();
    slice->setDaxChannel(1);
    radio.reserveSlice(slice->sliceId(), QStringLiteral("FT8 receiver"));
    Ft8Config saved;
    saved.daxChannel = 3;
    Access::show(window, saved);
    Ft8Status st;
    st.audio = true;
    st.daxChannelBound = 1;
    Access::status(window, st);
    check(texts(Access::dax(window)) == QStringList({"1"}), "FT8: the receiver's own channel is unlabeled");
    st.audio = false;
    st.daxChannelBound = -1;
    Access::status(window, st);
    check(texts(Access::dax(window)) == QStringList({"1"}),
          "FT8: and stays unlabeled through a gap in its audio");
    radio.disconnectFromRadio();
}

void windowsCloseWithTheSession()
{
    RadioModel radio;
    QPointer<Ft8ConfigureWindow> ft8 = new Ft8ConfigureWindow(&radio);
    ft8->setAttribute(Qt::WA_DeleteOnClose);
    QPointer<WsprConfigureWindow> wspr = new WsprConfigureWindow(&radio);
    wspr->setAttribute(Qt::WA_DeleteOnClose);
    check(connectDemo(radio), "the demo radio connects for the close check");
    ft8->show();
    wspr->show();
    radio.disconnectFromRadio();
    pumpUntil([&] { return !radio.isConnected(); });
    destroyClosed();
    check(ft8.isNull(), "the FT8 window closes when the radio session ends");
    check(wspr.isNull(), "the WSPR window closes when the radio session ends");
    delete ft8.data();
    delete wspr.data();
}

void ft8SaveFinishesFirst()
{
    RadioModel radio;
    QPointer<Ft8ConfigureWindow> ft8 = new Ft8ConfigureWindow(&radio);
    ft8->setAttribute(Qt::WA_DeleteOnClose);
    check(connectDemo(radio), "the demo radio connects for the save check");
    Ft8Config saved;
    Access::show(*ft8, saved);
    Access::setBusy(*ft8);
    ft8->show();
    radio.disconnectFromRadio();
    pumpUntil([&] { return !radio.isConnected(); });
    destroyClosed();
    check(!ft8.isNull(), "FT8: a save in flight, whose reply may carry the admin token, keeps the window");
    if (ft8) {
        Access::setTokenSaving(*ft8, true);
        emit Access::client(*ft8)->configSaved(saved, QString());
        destroyClosed();
    }
    check(!ft8.isNull(), "FT8: storing a new admin token also finishes first");
    if (ft8) {
        Access::setTokenSaving(*ft8, false);
        emit Access::client(*ft8)->configSaved(saved, QString());
        destroyClosed();
    }
    check(ft8.isNull(), "FT8: once it is answered the window closes, the session having ended");
    delete ft8.data();

    RadioModel other;
    QPointer<Ft8ConfigureWindow> failed = new Ft8ConfigureWindow(&other);
    failed->setAttribute(Qt::WA_DeleteOnClose);
    check(connectDemo(other), "the demo radio connects for the failed-save check");
    Access::show(*failed, saved);
    Access::setBusy(*failed);
    failed->show();
    other.disconnectFromRadio();
    pumpUntil([&] { return !other.isConnected(); });
    if (failed) {
        emit Access::client(*failed)->requestFailed(QStringLiteral("save"), QStringLiteral("refused"), false);
        destroyClosed();
    }
    check(!failed.isNull(), "FT8: a failed save is left on screen");
    delete failed.data();
}

void wsprUpdateFinishesFirst()
{
    RadioModel radio;
    QPointer<WsprConfigureWindow> wspr = new WsprConfigureWindow(&radio);
    wspr->setAttribute(Qt::WA_DeleteOnClose);
    check(connectDemo(radio), "the demo radio connects for the Update check");
    WsprConfig saved;
    Access::show(*wspr, saved);
    Access::startUpdate(*wspr);
    wspr->show();
    radio.disconnectFromRadio();
    pumpUntil([&] { return !radio.isConnected(); });
    destroyClosed();
    check(!wspr.isNull(), "WSPR: through an Update the window stays to put the settings back");
    if (wspr) {
        Access::endUpdate(*wspr, QStringLiteral("error"));
        destroyClosed();
    }
    check(!wspr.isNull(), "WSPR: an Update that failed is left on screen");
    if (wspr) {
        Access::startUpdate(*wspr);
        Access::endUpdate(*wspr, QStringLiteral("ok"));
        destroyClosed();
    }
    check(wspr.isNull(), "WSPR: one that succeeded closes the window, the session having ended");
    delete wspr.data();
}

void wsprKeepsAHighChannel()
{
    RadioModel radio;
    WsprConfigureWindow window(&radio);
    check(connectDemo(radio), "the demo radio connects for the WSPR window");
    WsprConfig saved;
    saved.daxChannel = 6;
    Access::show(window, saved);
    ReceiverDaxCombo* dax = Access::dax(window);
    check(texts(dax) == QStringList({"1"}) && dax->currentIndex() == -1
              && dax->placeholderText() == QStringLiteral("Saved channel 6 is unavailable"),
          "WSPR: only the radio's channel is offered and the saved 6 is flagged");
    check(Access::collect(window).daxChannel == 6 && !Access::apply(window)->isEnabled(),
          "WSPR: nothing changed, so Apply stays off and would keep 6");
    radio.disconnectFromRadio();

    WsprConfigureWindow unknown(nullptr);
    Access::show(unknown, saved);
    check(Access::dax(unknown)->currentData().toInt() == 6 && Access::collect(unknown).daxChannel == 6
              && !Access::apply(unknown)->isEnabled(),
          "WSPR: with the radio's count unknown a saved 6 is offered and selected, not shown as 1");
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile("receiver-configure-window");
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    AppSettings::instance().load();

    chooserKeepsTheSavedChannel();
    ft8OnAOneChannelRadio();
    ft8ChannelStillBeingApplied();
    heldChannelLabeled();
    ownChannelThroughAnAudioGap();
    windowsCloseWithTheSession();
    ft8SaveFinishesFirst();
    wsprUpdateFinishesFirst();
    wsprKeepsAHighChannel();

    std::printf("%s\n", g_failures ? "FAILED" : "ALL PASSED");
    return g_failures ? 1 : 0;
}
