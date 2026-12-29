#pragma once

#include <QList>
#include <QSet>
#include <QString>

// Which slices are a split pair. Adding a receive slice is not split, and a Flex
// has no split key in its slice status, so two slices sharing a pan are a pair
// only when somebody asked for one: the SPLIT control, or a rigctld, CAT or TCI
// client. The radio still decides whether the pair is live, through which slice
// holds TX and which slices exist.
namespace AetherSDR::SplitPairs {

struct Slice {
    int id{-1};
    QString panId;
    bool tx{false};
    bool diversityChild{false};
};

struct Request {
    int rxId{-1};
    int txId{-1};
    bool ownTxPan{false};   // SPLIT opened a pan for the TX receiver (#7669)
    bool client{false};     // a rigctld, CAT or TCI client asked, not SPLIT
};

// Live pairs, in request order, at most one on any pan. List the GUI's own
// request first so that it wins.
inline QList<Request> resolve(const QList<Slice>& slices, const QList<Request>& requests)
{
    const auto find = [&slices](int id) -> const Slice* {
        for (const Slice& s : slices) {
            if (s.id == id) { return &s; }
        }
        return nullptr;
    };
    QList<Request> live;
    QSet<QString> usedPans;
    for (const Request& r : requests) {
        const Slice* rx = find(r.rxId);
        const Slice* tx = find(r.txId);
        if (!rx || !tx || rx == tx || rx->tx || !tx->tx) { continue; }
        // A diversity child shares its parent's pan and is never a partner (#3980).
        if (rx->diversityChild) { continue; }
        if (rx->panId != tx->panId && !r.ownTxPan) { continue; }
        if (usedPans.contains(rx->panId) || usedPans.contains(tx->panId)) { continue; }
        usedPans << rx->panId << tx->panId;
        live << r;
    }
    return live;
}

// What SPLIT on a slice does.
struct ToggleAction {
    enum class Kind { Nothing, Enter, EndGui, EndClient, RefusedKeyed };
    Kind kind{Kind::Nothing};
    int rxId{-1};   // EndClient: the pair to end
    int txId{-1};
};

struct ToggleInputs {
    int sliceId{-1};
    bool fromBadge{false};   // the badge; else the shortcut or a controller button
    bool guiSplit{false};    // SPLIT's own split is running or being created
    int guiRxId{-1};
    bool transmitting{false};
};

// Ending a split removes its TX slice, so only a slice in that split may end
// it. The badge ends one from the RX slice alone (the TX slice's reads SWAP). A
// slice beside a running split does nothing: starting another would take TX away.
inline ToggleAction toggle(const QList<Slice>& slices, const QList<Request>& live,
                           const ToggleInputs& in)
{
    using Kind = ToggleAction::Kind;
    const Slice* target = nullptr;
    for (const Slice& s : slices) {
        if (s.id == in.sliceId) { target = &s; }
    }
    bool besideClientSplit = false;
    for (const Request& pair : live) {
        if (!pair.client || !target) { continue; }
        if (in.sliceId == pair.rxId || (in.sliceId == pair.txId && !in.fromBadge)) {
            // Mid-over this would delete the slice the client transmits on.
            if (in.transmitting) { return {Kind::RefusedKeyed}; }
            return {Kind::EndClient, pair.rxId, pair.txId};
        }
        for (const Slice& s : slices) {
            besideClientSplit |= s.id == pair.txId && s.panId == target->panId;
        }
    }
    if (in.guiSplit) {
        return {!in.fromBadge || in.sliceId == in.guiRxId ? Kind::EndGui : Kind::Nothing};
    }
    return {target && !besideClientSplit ? Kind::Enter : Kind::Nothing};
}

} // namespace AetherSDR::SplitPairs
