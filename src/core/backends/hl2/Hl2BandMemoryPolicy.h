#pragma once

namespace AetherSDR::hl2 {

constexpr int clampDb(int minDb, int v, int maxDb)
{
    return v < minDb ? minDb : (v > maxDb ? maxDb : v);
}

constexpr int kLnaGainMinDb = -12;
constexpr int kLnaGainMaxDb = 48;
constexpr int kLnaGainStepDb = 1;
constexpr int kLnaDefaultGainDb = 20;

struct ConnectLna {
    int liveDb = 0;
    bool sessionPin = false;
};

inline ConnectLna connectLna(bool haveRestoredState,
                             bool hasStoredEntry, int storedDb,
                             bool paramPresent, int paramDb,
                             int defaultDb, int minDb, int maxDb)
{
    ConnectLna out;
    if (paramPresent) {
        out.liveDb = clampDb(minDb, paramDb, maxDb);
        out.sessionPin = haveRestoredState && hasStoredEntry && out.liveDb != storedDb;
        return out;
    }
    if (haveRestoredState) {
        out.liveDb = clampDb(minDb, hasStoredEntry ? storedDb : defaultDb, maxDb);
        return out;
    }
    out.liveDb = defaultDb;
    return out;
}

inline int bandMemoryWriteback(int liveDb, bool sessionPin,
                               bool hasStoredEntry, int storedDb)
{
    if (sessionPin && hasStoredEntry) {
        return storedDb;
    }
    return liveDb;
}

}
