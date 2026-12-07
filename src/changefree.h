// After an accepted bike change: which vehicle record to free, if any.
//
// On CHANGEANSWER rej 0 the game builds the new bike in the FIRST FREE vehicle record
// (0x6ABB0, mode 34) and moves the own-vehicle index [0xE62710] (record + 1) to it, but
// never tears the old record down: the old bike stays on the pit stand, the new one spawns
// inside it, and a change made on track leaves a frozen rider with physics behind. FrostMod
// snapshots the index when an accepting CHANGEANSWER arrives, whoever sent the request (its
// own panel or the game's menu), and frees the old record once the index has moved.
// Map: net/change.c.
//
// Pure - no Win32, no game - so tests/changefree_test.cpp runs it in CI.
#pragma once

namespace frostmod {

// What the own-vehicle index said before the change was sent, and what the old record
// looked like then.
struct ChangeSnapshot {
    int index = -1;       // record index (the global minus one); -1 = nothing to free
    int key = 0;          // its race number (vehicle +0x0C)
};

enum class ChangeFree { Wait, Free, Drop };

// The record to free once CHANGEANSWER code `rej` has been handled, from the own vehicle as it
// stood when the answer came in (index = the global minus one). Only an accept (0) moves the
// own vehicle; a refusal leaves it where it is.
inline ChangeSnapshot SnapshotOnAnswer(int rej, int index, int key, int vehicleMax) {
    if (rej != 0 || index < 0 || index >= vehicleMax) return {};
    return {index, key};
}

// Is the player riding? Read live on a server (2026-09-27): the pits are the stack
// {chat, pit, multi_pit} (settings on top while open), riding is {mtrackm}; "mtrack" is the
// same screen's other variant. A change accepted while riding makes the game build the new
// bike in the pits while the ride goes on without one: a black screen until the player goes
// back to the pits. So: riding = a track page on the stack and no pit page under it.
inline bool PageIs(const char* s, const char* want) {
    if (!s) return false;
    while (*s && *s == *want) { ++s; ++want; }
    return *s == 0 && *want == 0;
}
inline bool PagesShowRiding(const char* const* names, int n) {
    bool track = false;
    for (int i = 0; i < n; ++i) {
        const char* s = names[i];
        if (PageIs(s, "pit") || PageIs(s, "multi_pit") || PageIs(s, "testingday_pit") ||
            PageIs(s, "straightrhythm_pit"))
            return false;
        if (PageIs(s, "mtrack") || PageIs(s, "mtrackm")) track = true;
    }
    return track;
}

// Decide, once a frame after the accept.
//   nowIndex   the own-vehicle index now (global minus one)
//   oldLive    old record's +0x00 is non-zero
//   oldKey     old record's race number now
//   elapsedMs  since the accept
// Free only on a real move to another valid record, only while the old record still holds
// what it held (not zeroed, not reused by someone else), and only inside the timeout: slot
// and race number do not identify a record across a disconnect, so a stale decision must
// expire rather than wait for a match. A rejoin never arms this.
inline ChangeFree DecideChangeFree(const ChangeSnapshot& s, int nowIndex, bool oldLive, int oldKey,
                                   unsigned long long elapsedMs, int vehicleMax,
                                   unsigned long long timeoutMs = 10000) {
    if (s.index < 0 || s.index >= vehicleMax) return ChangeFree::Drop;
    if (elapsedMs >= timeoutMs) return ChangeFree::Drop;
    if (!oldLive || oldKey != s.key) return ChangeFree::Drop;        // already gone / reused
    if (nowIndex >= 0 && nowIndex < vehicleMax && nowIndex != s.index) return ChangeFree::Free;
    return ChangeFree::Wait;
}

}  // namespace frostmod
