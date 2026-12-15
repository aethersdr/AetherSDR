#pragma once

namespace AetherSDR {

// Saved layout and the legacy boolean marker from older versions.
inline constexpr char kFloatingPanIdsKey[] = "FloatingPanIds";
inline constexpr char kFloatingRestorePendingKey[] = "FloatingPanRestorePending";
inline constexpr char kSettingsFalse[] = "False";

enum class FloatingRestoreAction {
    Replay,
    DropSavedIds,
    ClearStaleMarker,
    // A live process is also settling. Leave the shared layout alone until
    // its writer has finished.
    Defer,
};

constexpr FloatingRestoreAction evaluateFloatingRestore(bool haveSavedIds,
                                                        bool staleMarker,
                                                        bool liveOwner = false)
{
    if (!staleMarker) {
        return FloatingRestoreAction::Replay;
    }
    if (liveOwner) {
        return FloatingRestoreAction::Defer;
    }
    return haveSavedIds ? FloatingRestoreAction::DropSavedIds
                        : FloatingRestoreAction::ClearStaleMarker;
}

// What the starting session must persist for a given action.
//
// Split out of the caller's switch so the *writes* are pinned by the test, not
// only the decision. The mutation that matters is deleting the marker-clearing
// write: the guard would then stay armed forever and every subsequent launch
// would drop the layout — a worse bug than the one it fixes — while
// evaluateFloatingRestore() still returned the right answer and the suite
// still passed. Routing the writes through a pure function makes that mutation
// fail a test instead of merely contradicting a comment.
struct FloatingRestoreWrites {
    bool clearSavedIds;  // blank kFloatingPanIdsKey
    bool clearMarker;    // retire the marker after persisting any layout change
};

constexpr FloatingRestoreWrites floatingRestoreWrites(FloatingRestoreAction action)
{
    switch (action) {
    case FloatingRestoreAction::DropSavedIds:
        return {true, true};
    case FloatingRestoreAction::ClearStaleMarker:
        return {false, true};
    case FloatingRestoreAction::Replay:
    case FloatingRestoreAction::Defer:
        break;
    }
    // Replay is the untouched-state case: a healthy session must not write to
    // the store just because it looked at it.
    return {false, false};
}

// What a read-back of the store shows after the recovery's save.
struct FloatingRestoreDiskState {
    bool idsRowRead;        // the FloatingPanIds row was read from disk
    bool idsRowEmpty;       // ...and it is empty
    bool legacyRowRetired;  // the legacy boolean row was read back as False
};

// Whether the recovery's writes reached disk, so its markers may be retired and
// the operator told. Retiring before that would let a failed save replay the
// crash on the next launch with nothing left to stop it.
constexpr bool floatingRestorePersisted(FloatingRestoreWrites writes, bool legacyPending,
                                        FloatingRestoreDiskState disk)
{
    if (writes.clearSavedIds && (!disk.idsRowRead || !disk.idsRowEmpty)) {
        return false;
    }
    return !legacyPending || disk.legacyRowRetired;
}

} // namespace AetherSDR
