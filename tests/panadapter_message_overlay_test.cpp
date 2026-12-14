// Collapse semantics for owner-managed panadapter status cards (#4387).
//
// The KiwiSDR connection card is re-asserted from ~10 event-driven sync sites
// (slice retune, waterfall availability, queue-position ticks). That is exactly
// why it cannot be *dismissible*: a close would be undone by the next
// re-assertion, and in a quiet state that never re-syncs it would instead hide
// the only indicator that the pan is stale while TX stays inhibited.
//
// Collapsing has to thread that needle: the card must get out of the way, stay
// out of the way across owner re-assertion, and never disappear entirely while
// its condition holds.
#include "gui/PanadapterMessageOverlay.h"
#include "gui/SpectrumRhiFailureState.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QPushButton>
#include <QStringList>
#include <QEventLoop>
#include <QVariantMap>

#include <cstdio>

using AetherSDR::PanadapterMessageOverlay;
using AetherSDR::PanadapterOverlayMessage;
using AetherSDR::SpectrumRhiFailureState;

namespace {

int failures = 0;

void check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

PanadapterOverlayMessage kiwiCard(const QString& detail = QStringLiteral("Disconnected"))
{
    PanadapterOverlayMessage m;
    m.id = QStringLiteral("kiwi.connection");
    m.title = QStringLiteral("Not connected to KiwiSDR");
    m.detail = detail;
    m.timeoutMs = 0;
    m.dismissible = false;
    m.collapsible = true;
    return m;
}

QVariantMap findMessage(const PanadapterMessageOverlay& overlay, const QString& id)
{
    for (const QVariant& entry : overlay.messageSnapshot()) {
        const QVariantMap m = entry.toMap();
        if (m.value(QStringLiteral("id")).toString() == id) {
            return m;
        }
    }
    return {};
}

// Card geometry in the snapshot is the animated rect, which eases toward the
// laid-out target at 16 ms per step. Spin the loop until it stops moving so
// size assertions measure the settled card rather than a frame mid-transition.
QVariantMap settledMessage(const PanadapterMessageOverlay& overlay,
                           const QString& id)
{
    QElapsedTimer overall;
    overall.start();
    QVariantMap previous;
    int stableChunks = 0;
    // Sample in 50 ms chunks (≈3 animation ticks each) rather than per
    // processEvents() call. Polling faster than the 16 ms timer sees the same
    // geometry repeatedly before the animation has even started and would
    // report the pre-transition size as "settled".
    while (overall.elapsed() < 4000) {
        QElapsedTimer chunk;
        chunk.start();
        while (chunk.elapsed() < 50) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        const QVariantMap current = findMessage(overlay, id);
        const bool unchanged = !previous.isEmpty()
            && current.value(QStringLiteral("geometry"))
                   == previous.value(QStringLiteral("geometry"));
        stableChunks = unchanged ? stableChunks + 1 : 0;
        previous = current;
        if (stableChunks >= 4 && overall.elapsed() >= 300) {
            return current;
        }
    }
    return previous;
}

bool waitForMessageRemoval(const PanadapterMessageOverlay& overlay,
                           const QString& id)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 2000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (findMessage(overlay, id).isEmpty()) {
            return true;
        }
    }
    return false;
}

// The card is never dismissible, so the owner stays the only thing that can
// remove it. This is the invariant the #3999 review established and #4387 must
// not break.
void testOwnerManagedCardIsNotDismissible()
{
    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    overlay.upsertMessage(kiwiCard());

    const QVariantMap m = findMessage(overlay, QStringLiteral("kiwi.connection"));
    check(!m.isEmpty(), "the card is present");
    check(!m.value(QStringLiteral("dismissible")).toBool(),
          "the KiwiSDR status card is not user-dismissible");
    check(m.value(QStringLiteral("collapsible")).toBool(),
          "the KiwiSDR status card is collapsible instead");
    check(!m.value(QStringLiteral("collapsed")).toBool(),
          "the card starts expanded");
}

// The core of #4387: collapsing must actually shrink the card, and must not be
// undone by the owner re-asserting it.
void testCollapseSurvivesOwnerReassertion()
{
    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    overlay.upsertMessage(kiwiCard());

    check(overlay.setMessageCollapsed(QStringLiteral("kiwi.connection"), true),
          "collapsing a collapsible card is accepted");
    check(overlay.isMessageCollapsed(QStringLiteral("kiwi.connection")),
          "the card reports collapsed");

    // Identical re-assertion — the common case from the sync sites.
    overlay.upsertMessage(kiwiCard());
    check(overlay.isMessageCollapsed(QStringLiteral("kiwi.connection")),
          "an identical owner re-assertion does not re-expand the card");

    // Content-changing re-assertion — a queue-position tick rewrites `detail`
    // several times a minute, which is what made a dismissal resurrect.
    overlay.upsertMessage(kiwiCard(QStringLiteral("Waiting - queue position 3")));
    check(overlay.isMessageCollapsed(QStringLiteral("kiwi.connection")),
          "a detail change does not re-expand the card");
    overlay.upsertMessage(kiwiCard(QStringLiteral("Waiting - queue position 2")));
    check(overlay.isMessageCollapsed(QStringLiteral("kiwi.connection")),
          "repeated detail churn does not re-expand the card");

    const QVariantMap m = findMessage(overlay, QStringLiteral("kiwi.connection"));
    check(m.value(QStringLiteral("collapsed")).toBool(),
          "the snapshot reports the card as collapsed");
}

// Collapsed still means visible. The failure mode this guards is an operator
// looking at a local Flex trace, believing it is the remote Kiwi, with TX
// refused and no on-screen reason.
void testCollapsedCardRemainsPresent()
{
    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    overlay.upsertMessage(kiwiCard());
    overlay.setMessageCollapsed(QStringLiteral("kiwi.connection"), true);

    check(overlay.hasMessages(),
          "a collapsed card is still a live message");
    const QVariantMap m = findMessage(overlay, QStringLiteral("kiwi.connection"));
    check(!m.isEmpty(), "a collapsed card still appears in the snapshot");
    check(!m.value(QStringLiteral("title")).toString().isEmpty(),
          "a collapsed card still carries its title as the visible indicator");
    check(!overlay.accessibleDescription().contains(
              QStringLiteral("No panadapter messages")),
          "a collapsed card is still announced to assistive tech");
}

// #4387 is "the box permanently obscures the panadapter", so collapsing has to
// measurably shrink it — including being narrower, since flipping `dismissible`
// on alone would have made the card marginally *wider*.
void testCollapsedCardIsSmaller()
{
    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    overlay.upsertMessage(
        kiwiCard(QStringLiteral("Disconnected - the remote receiver refused the "
                                "session, and this is a deliberately long detail "
                                "line so the expanded card wraps to several rows")));

    const QVariantMap expanded = settledMessage(overlay, QStringLiteral("kiwi.connection"));
    const QVariantMap expandedGeom =
        expanded.value(QStringLiteral("geometry")).toMap();
    const int expandedH = expandedGeom.value(QStringLiteral("h")).toInt();
    const int expandedW = expandedGeom.value(QStringLiteral("w")).toInt();
    check(expandedH > 0 && expandedW > 0, "expanded card has a geometry");

    overlay.setMessageCollapsed(QStringLiteral("kiwi.connection"), true);
    const QVariantMap collapsed = settledMessage(overlay, QStringLiteral("kiwi.connection"));
    const QVariantMap collapsedGeom =
        collapsed.value(QStringLiteral("geometry")).toMap();
    const int collapsedH = collapsedGeom.value(QStringLiteral("h")).toInt();
    const int collapsedW = collapsedGeom.value(QStringLiteral("w")).toInt();

    check(collapsedH < expandedH,
          "collapsing makes the card shorter");
    check(collapsedW < expandedW,
          "collapsing makes the card narrower");
}

// The owner removing the card means the condition ended. A later re-raise is a
// new occurrence and must be fully visible rather than silently collapsed.
void testOwnerRemovalClearsCollapse()
{
    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    overlay.upsertMessage(kiwiCard());
    overlay.setMessageCollapsed(QStringLiteral("kiwi.connection"), true);
    check(overlay.isMessageCollapsed(QStringLiteral("kiwi.connection")),
          "collapsed before the owner removes it");

    // setKiwiSdrConnectionOverlay(false) — the Kiwi reconnected.
    overlay.removeMessage(QStringLiteral("kiwi.connection"));
    check(!overlay.isMessageCollapsed(QStringLiteral("kiwi.connection")),
          "owner removal clears the collapse");

    // ... and later drops again.
    overlay.upsertMessage(kiwiCard());
    check(!overlay.isMessageCollapsed(QStringLiteral("kiwi.connection")),
          "a fresh occurrence is shown expanded, not silently collapsed");
}

void testExpandRestoresTheFullCard()
{
    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    overlay.upsertMessage(kiwiCard());
    overlay.setMessageCollapsed(QStringLiteral("kiwi.connection"), true);
    check(overlay.setMessageCollapsed(QStringLiteral("kiwi.connection"), false),
          "expanding is accepted");
    check(!overlay.isMessageCollapsed(QStringLiteral("kiwi.connection")),
          "the card reports expanded again");
    const QVariantMap m = findMessage(overlay, QStringLiteral("kiwi.connection"));
    check(!m.value(QStringLiteral("collapsed")).toBool(),
          "the snapshot reports the card as expanded");
}

// The collapsed branch is a separate paint path, so prove it actually draws:
// ink on screen, and materially less of it than the expanded card. A collapsed
// card that rendered nothing would satisfy every geometry assertion above while
// leaving the operator with no indicator at all.
void testCollapsedCardStillPaints()
{
    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    overlay.upsertMessage(
        kiwiCard(QStringLiteral("Disconnected - the remote receiver refused the "
                                "session, and this is a deliberately long detail "
                                "line so the expanded card wraps to several rows")));

    const auto inkedPixels = [&overlay]() {
        const QImage image = overlay.grab().toImage()
                                 .convertToFormat(QImage::Format_ARGB32);
        int inked = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                if (qAlpha(image.pixel(x, y)) > 8) {
                    ++inked;
                }
            }
        }
        return inked;
    };

    settledMessage(overlay, QStringLiteral("kiwi.connection"));
    const int expandedInk = inkedPixels();
    check(expandedInk > 0, "the expanded card paints");

    overlay.setMessageCollapsed(QStringLiteral("kiwi.connection"), true);
    settledMessage(overlay, QStringLiteral("kiwi.connection"));
    const int collapsedInk = inkedPixels();

    check(collapsedInk > 0,
          "the collapsed card still paints — it is an indicator, not a hide");
    check(collapsedInk < expandedInk,
          "the collapsed card covers less of the panadapter than the expanded one");
}

// A plain dismissible card is unaffected by any of this.
void testNonCollapsibleCardRejectsCollapse()
{
    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    PanadapterOverlayMessage m;
    m.id = QStringLiteral("plain.card");
    m.title = QStringLiteral("Transmit disabled");
    m.detail = QStringLiteral("Slice is locked");
    overlay.upsertMessage(m);

    check(!overlay.setMessageCollapsed(QStringLiteral("plain.card"), true),
          "a non-collapsible card refuses to collapse");
    check(!overlay.isMessageCollapsed(QStringLiteral("plain.card")),
          "and does not report itself collapsed");
    check(!overlay.setMessageCollapsed(QStringLiteral("no.such.card"), true),
          "an unknown id is refused");
}

// Action buttons: on the card, inside it at any pan width, announced with the
// card's text, run once and close the card. Other cards carry none.
void testCardActions()
{
    for (const int width : {900, 420, 260}) {
        PanadapterMessageOverlay overlay;
        overlay.resize(width, 500);
        overlay.show();
        int opened = 0;
        int raised = 0;
        PanadapterOverlayMessage m;
        m.id = QStringLiteral("quiet.card");
        m.title = QStringLiteral("Notice");
        m.detail = QStringLiteral("Your microphone is very quiet, and the sentence that says "
                                  "so is long enough to wrap on every width tested here.");
        m.timeoutMs = 20000;
        m.actions = {{QStringLiteral("Open sound settings"), [&opened] { ++opened; }},
                     {QStringLiteral("Raise input level..."), [&raised] { ++raised; }}};
        overlay.upsertMessage(m);
        const QVariantMap settled = settledMessage(overlay, m.id);
        check(settled.value(QStringLiteral("actions")).toStringList().size() == 2,
              "the snapshot lists the actions");
        const QVariantMap g = settled.value(QStringLiteral("geometry")).toMap();
        const QRect card(g.value(QStringLiteral("x")).toInt(), g.value(QStringLiteral("y")).toInt(),
                         g.value(QStringLiteral("w")).toInt(), g.value(QStringLiteral("h")).toInt());
        const QList<QPushButton*> buttons = overlay.findChildren<QPushButton*>();
        check(buttons.size() == 2, "a card with two actions has two buttons");
        for (QPushButton* button : buttons) {
            check(button->isVisible() && card.contains(button->geometry()),
                  "the button is visible inside its card");
            check(button->accessibleName() == button->text()
                      && button->accessibleDescription() == m.detail,
                  "the button is announced with the card's text");
            check(button->focusPolicy() & Qt::TabFocus, "the button is reachable by keyboard");
        }
        if (buttons.size() == 2) {
            check(!buttons[0]->geometry().intersects(buttons[1]->geometry()),
                  "the buttons do not overlap");
            buttons[1]->click();
            check(raised == 1 && opened == 0, "a click runs its own action");
            buttons[1]->click();
            check(raised == 1, "a closing card runs nothing more");
        }
        check(waitForMessageRemoval(overlay, m.id), "a click closes the card");
    }

    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    overlay.upsertMessage(kiwiCard());
    settledMessage(overlay, QStringLiteral("kiwi.connection"));
    check(overlay.findChildren<QPushButton*>().isEmpty(), "a card without actions has no button");

    // The quiet-mic card keeps its id while its actions change: no stale button survives.
    PanadapterMessageOverlay changing;
    changing.resize(900, 500);
    changing.show();
    PanadapterOverlayMessage m;
    m.id = QStringLiteral("quiet.card");
    m.title = QStringLiteral("Notice");
    m.detail = QStringLiteral("Your microphone is very quiet.");
    m.timeoutMs = 20000;
    m.actions = {{QStringLiteral("Open sound settings"), [] {}},
                 {QStringLiteral("Raise input level..."), [] {}}};
    changing.upsertMessage(m);
    settledMessage(changing, m.id);
    m.actions = {{QStringLiteral("Open sound settings"), [] {}}};
    changing.upsertMessage(m);
    settledMessage(changing, m.id);
    QStringList visible;
    for (QPushButton* button : changing.findChildren<QPushButton*>()) {
        if (button->isVisible()) {
            visible << button->text();
        }
    }
    check(visible == QStringList{QStringLiteral("Open sound settings")},
          "re-upsert with one action shows one button");
    check(!visible.contains(QStringLiteral("Raise input level...")),
          "no stale Raise button survives the re-upsert");

    // Same actions, new text: the reused buttons are announced with the new card.
    PanadapterMessageOverlay renamed;
    renamed.resize(900, 500);
    renamed.show();
    m.detail = QStringLiteral("Old Mic is very quiet.");
    m.actions = {{QStringLiteral("Open sound settings"), [] {}},
                 {QStringLiteral("Raise input level..."), [] {}}};
    renamed.upsertMessage(m);
    settledMessage(renamed, m.id);
    m.detail = QStringLiteral("New Mic is very quiet.");
    renamed.upsertMessage(m);
    settledMessage(renamed, m.id);
    bool allNew = true;
    int shown = 0;
    for (QPushButton* button : renamed.findChildren<QPushButton*>()) {
        if (button->isVisible()) {
            ++shown;
            allNew = allNew && button->accessibleDescription() == m.detail;
        }
    }
    check(shown == 2 && allNew, "reused buttons are described with the new card's text");
}

void testRhiFailureStateAndWarningContract()
{
    SpectrumRhiFailureState state;
    check(!state.failed(), "QRhi failure state starts clear");
    check(state.report(QStringLiteral("boom")),
          "the first QRhi failure is accepted");
    check(!state.report(QStringLiteral("later failure")),
          "a repeated QRhi failure is deduplicated");
    check(state.reason() == QStringLiteral("boom"),
          "the first QRhi failure reason remains authoritative");
    check(state.rendererDescription() == QStringLiteral("QRhi failed: boom"),
          "renderer diagnostics expose the latched failure");

    PanadapterMessageOverlay overlay;
    overlay.resize(900, 500);
    overlay.upsertMessage(state.warningMessage(
        QStringLiteral("Spectrum renderer unavailable"),
        QStringLiteral("boom")));

    const QVariantMap message =
        findMessage(overlay, QStringLiteral("rhi.render-failed"));
    check(!message.isEmpty(), "the QRhi failure warning is present");
    check(message.value(QStringLiteral("timeoutMs")).toInt() == 0,
          "the QRhi failure warning is persistent");
    check(!message.value(QStringLiteral("dismissible")).toBool(),
          "the QRhi failure warning is not dismissible");
    check(message.value(QStringLiteral("collapsible")).toBool(),
          "the QRhi failure warning is collapsible");
    check(message.value(QStringLiteral("tone")).toString()
              == QStringLiteral("warning"),
          "the QRhi failure warning uses warning tone");

    check(state.clear(), "QRhi recovery clears the latched failure");
    overlay.removeMessage(QStringLiteral("rhi.render-failed"));
    check(!state.failed() && state.reason().isEmpty(),
          "QRhi recovery clears the diagnostic state");
    check(waitForMessageRemoval(overlay, QStringLiteral("rhi.render-failed")),
          "QRhi recovery removes the warning");
    check(!state.clear(), "clearing an already-clear failure is idempotent");
}

} // namespace

int main(int argc, char** argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);
    testOwnerManagedCardIsNotDismissible();
    testCollapseSurvivesOwnerReassertion();
    testCollapsedCardRemainsPresent();
    testCollapsedCardIsSmaller();
    testOwnerRemovalClearsCollapse();
    testExpandRestoresTheFullCard();
    testCollapsedCardStillPaints();
    testNonCollapsibleCardRejectsCollapse();
    testCardActions();
    testRhiFailureStateAndWarningContract();
    if (failures == 0) {
        std::puts("Panadapter message overlay tests passed");
    }
    return failures == 0 ? 0 : 1;
}
