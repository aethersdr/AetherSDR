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

} // namespace AetherSDR::SplitPairs
