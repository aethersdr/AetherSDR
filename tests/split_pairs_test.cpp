#include "gui/SplitPairs.h"

#include <QFile>

#include <cstdio>

using namespace AetherSDR::SplitPairs;

namespace {

int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    failures += ok ? 0 : 1;
}

bool only(const QList<Request>& pairs, int rx, int tx)
{
    return pairs.size() == 1 && pairs.first().rxId == rx && pairs.first().txId == tx;
}

QString between(const char* name, const char* start, const char* end)
{
    QFile file(QStringLiteral(AETHER_SOURCE_DIR "/src/gui/") + QLatin1String(name));
    if (!file.open(QIODevice::ReadOnly)) { return {}; }
    const QString text = QString::fromUtf8(file.readAll());
    const qsizetype from = text.indexOf(QLatin1String(start));
    const qsizetype to = from < 0 ? -1 : text.indexOf(QLatin1String(end), from);
    return to < 0 ? QString() : text.mid(from, to - from);
}

} // namespace

int main()
{
    const QString p1 = QStringLiteral("0x40000000");
    const QString p2 = QStringLiteral("0x40000001");
    const Slice rxA{0, p1, false};
    const Slice txA{0, p1, true};
    const Slice rxB{1, p1, false};
    const Slice txB{1, p1, true};

    check(resolve({txA, rxB}, {}).isEmpty(), "+RX beside the TX slice is not a split");
    check(resolve({rxA, txB}, {}).isEmpty(), "TX moved to the second slice is not a split");
    check(only(resolve({rxA, txB}, {{0, 1}}), 0, 1), "a requested split is a pair");
    check(only(resolve({rxA, txB, {2, p1}}, {{0, 1}}), 0, 1), "a third slice does not join it");
    check(resolve({txA, rxB}, {{0, 1}}).isEmpty(), "TX back on the RX slice clears the pair");
    check(resolve({rxA, rxB, {2, p1, true}}, {{0, 1}}).isEmpty(), "TX on a third slice clears it");
    check(resolve({rxA}, {{0, 1}}).isEmpty(), "closing the TX slice clears it");
    check(resolve({txB}, {{0, 1}}).isEmpty(), "closing the RX slice clears it");
    check(resolve({rxA, txB}, {{0, -1}}).isEmpty(), "a split still being created is not a pair");
    check(resolve({{0, p1, false, true}, txB}, {{0, 1}}).isEmpty(),
          "a diversity child is never the RX half (#3980)");
    check(only(resolve({rxA, {1, p2, true}}, {{0, 1, true}}), 0, 1),
          "SPLIT on its own TX pan is a pair (#7669)");
    check(resolve({rxA, {1, p2, true}}, {{0, 1}}).isEmpty(),
          "a client's split across two pans shows no badges");
    check(only(resolve({rxA, txB, {2, p1}}, {{0, 1}, {2, 1}}), 0, 1),
          "one pair per pan, and the first request wins");

    // SPLIT on each slice: A (RX) and B (TX) are a client's split, C is beside it.
    using Kind = ToggleAction::Kind;
    const QList<Slice> abc{rxA, txB, {2, p1}, {3, p2}};
    const auto client = resolve(abc, {{0, 1, false, true}});
    const auto press = [&abc](const QList<Request>& live, const ToggleInputs& in) {
        return toggle(abc, live, in);
    };
    const auto endA = press(client, {0, true});
    check(endA.kind == Kind::EndClient && endA.rxId == 0 && endA.txId == 1,
          "the red SPLIT ends the client's split");
    check(press(client, {2, true}).kind == Kind::Nothing
              && press(client, {2, false}).kind == Kind::Nothing,
          "SPLIT on a third slice leaves the client's split alone, and starts none");
    check(press(client, {1, true}).kind == Kind::Nothing
              && press(client, {1, false}).kind == Kind::EndClient,
          "on the TX slice only the shortcut ends it");
    check(press(client, {0, true, false, -1, true}).kind == Kind::RefusedKeyed,
          "a client's split does not end while transmitting");
    check(press(client, {3, true}).kind == Kind::Enter, "a slice on another pan can start a split");
    check(press({}, {0, true}).kind == Kind::Enter && press({}, {9, true}).kind == Kind::Nothing,
          "with no split SPLIT starts one, on a slice that exists");
    const auto gui = resolve(abc, {{0, 1}, {0, 1, false, true}});
    check(press(gui, {0, true, true, 0}).kind == Kind::EndGui
              && press(gui, {2, true, true, 0}).kind == Kind::Nothing
              && press(gui, {2, false, true, 0}).kind == Kind::EndGui,
          "SPLIT's own split ends from its RX badge or the shortcut");

    // The badges and their clicks must read the same pairs.
    const QString swap = between("MainWindow_Wiring.cpp", "&VfoWidget::swapRequested", "});");
    check(swap.contains(QLatin1String("splitPairForSlice(")), "SWAP acts on the badge's pair");
    const QString badge = between("MainWindow_Wiring.cpp", "&VfoWidget::splitToggled", "});");
    check(badge.contains(QLatin1String("toggleSplit(sliceId, /*fromBadge=*/true);"))
              && badge.count(QLatin1Char(';')) == 1,
          "the SPLIT badge does only what toggleSplit() decides");
    const QString body = between("MainWindow_Wiring.cpp", "void MainWindow::toggleSplit(", "\n}\n");
    check(body.contains(QLatin1String("SplitPairs::toggle(splitPairSlices(), liveSplitPairs(),"))
              && body.count(QLatin1String("enterSplit(")) == 1
              && body.contains(QLatin1String("case Kind::Enter:\n        enterSplit(sliceId);")),
          "toggleSplit() starts a split only when SplitPairs::toggle() says so");
    const QString pairs = between("MainWindow.cpp", "MainWindow::liveSplitPairs() const", "\n}\n");
    check(pairs.contains(QLatin1String("SplitPairs::resolve("))
              && pairs.contains(QLatin1String("clientSplits()")),
          "the badges show requested splits, client ones included");
    return failures ? 1 : 0;
}
