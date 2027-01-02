// lookrefresh.h - put a changed outfit onto the rider without a restart.
//
// WHAT WAS MISSING. MXB App applies an outfit by writing the rider's profile.ini. The game reads
// that file once, when the profile loads, so a reload of the content lists (kReloadSteps) makes
// new mods selectable but leaves the rider in the old outfit. Until MXB App 0.18 the app made the
// game read it again, by starting a thread on the game's own profile reader from outside. That
// went away with the rest of the injection, and the verb that replaced it, refresh_paints, only
// rebuilds the paint lists and re-paints OTHER riders. So from then on "Apply" ended in
// "reloaded - new mods listed" and the outfit itself showed up after the next start.
//
// WHAT THIS DOES. The refresh_look verb calls the same reader from inside, on the game's own
// render thread: what picking the profile again in the menu would do.
//
// FINDING THE READER. Not by an address: it was 0xECD00 on beta21e and moves with every build.
// It is the one function that holds the backup path "%sprofiles\%s\profile.ini.bak"
// (tools/rederive's APP_LOADER_OFFSET rule), and it must also read the "directsteer" key, which
// only the profile reader does (mxbikes/engine/config.c). One string without the other, either
// string twice, or references from two functions, and the verb does nothing but say so.
//
// WHEN. Never inside an event: the rider on track was built from the old outfit, and the server
// was told about that one. It waits for the event to close, for a page that holds the content
// lists to close (refreshgate.h), and for a content reload to finish, since the reader looks the
// outfit's names up in those lists.
//
// Pure - no Win32, no game - so tests/lookrefresh_test.cpp runs it in CI.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace lookrefresh {

// A span of the loaded image, as RVAs.
struct Span { uint32_t rva, len; };

// The parts of the image the search reads: `img` is the module base.
struct Image {
    const uint8_t* img;
    Span text;    // .text
    Span rdata;   // .rdata, where the strings are
    Span pdata;   // the exception directory: {begin, end, unwind} RVAs, sorted by begin
};

inline constexpr char kBackup[] = "%sprofiles\\%s\\profile.ini.bak";
inline constexpr char kReadKey[] = "directsteer";

inline uint32_t U32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// The RVA of the C string `s` with its NUL in `where`; 0 when it is not there or is there twice.
// The NUL is what tells "directsteer" from "directsteer_maxtorque".
inline uint32_t FindString(const Image& im, Span where, const char* s) {
    const size_t n = std::strlen(s) + 1;
    const uint8_t* b = im.img + where.rva;
    uint32_t found = 0;
    for (size_t i = 0; i + n <= where.len; ++i) {
        if (b[i] != (uint8_t)s[0] || std::memcmp(b + i, s, n) != 0) continue;
        if (found) return 0;
        found = where.rva + (uint32_t)i;
    }
    return found;
}

// The first byte of the function holding code RVA `at`: its .pdata entry, followed through the
// chained unwind info a split function's later chunks carry. 0 when there is none.
inline uint32_t FunctionOf(const Image& im, uint32_t at) {
    const uint8_t* t = im.img + im.pdata.rva;
    size_t lo = 0, hi = im.pdata.len / 12;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (U32(t + mid * 12) <= at) lo = mid + 1; else hi = mid;
    }
    if (!lo) return 0;
    const uint8_t* e = t + (lo - 1) * 12;
    if (at >= U32(e + 4)) return 0;
    uint32_t begin = U32(e), unwind = U32(e + 8);
    for (int hops = 0; hops < 32; ++hops) {
        const uint8_t* u = im.img + unwind;
        if (!((u[0] >> 3) & 4)) return begin;              // UNW_FLAG_CHAININFO
        const uint8_t* next = u + 4 + 2 * ((u[2] + 1u) & ~1u);
        begin = U32(next);
        unwind = U32(next + 8);
    }
    return 0;
}

// The one function whose code takes the address of `target` (lea reg,[rip+target]); 0 when none
// does or more than one does.
inline uint32_t OwnerOf(const Image& im, uint32_t target) {
    const uint8_t* b = im.img + im.text.rva;
    uint32_t owner = 0;
    for (size_t i = 0; i + 7 <= im.text.len; ++i) {
        if ((b[i] != 0x48 && b[i] != 0x4C) || b[i + 1] != 0x8D || (b[i + 2] & 0xC7) != 0x05) continue;
        if (im.text.rva + (uint32_t)i + 7 + U32(b + i + 3) != target) continue;
        const uint32_t fn = FunctionOf(im, im.text.rva + (uint32_t)i);
        if (!fn || (owner && owner != fn)) return 0;
        owner = fn;
    }
    return owner;
}

// The profile reader's RVA, or 0.
inline uint32_t FindReader(const Image& im) {
    const uint32_t backup = FindString(im, im.rdata, kBackup);
    const uint32_t key = FindString(im, im.rdata, kReadKey);
    if (!backup || !key) return 0;
    const uint32_t fn = OwnerOf(im, backup);
    return fn && fn == OwnerOf(im, key) ? fn : 0;
}

// ---- when it may run ---------------------------------------------------------------------

// The app pulses the content reload and then sends this verb. They arrive on different channels,
// so the verb can be seen first: give the reload this long to show up.
constexpr uint64_t kSettleMs = 400;

enum class Wait { Idle, Settling, Event, Reload, Page, Run };

struct Now {
    uint64_t ms;
    bool inEvent;      // between EventInit and EventDeinit
    bool reloading;    // a content reload is running or waiting for a page to close
    bool pagesSafe;    // refreshgate.h
};

struct Pending {
    bool on = false;
    uint64_t since = 0;

    // Two requests in a row are one: the reader takes whatever the file says when it runs.
    void Ask(uint64_t now) { on = true; since = now; }

    // What it is waiting for. `Run` is handed out once.
    Wait Step(const Now& n) {
        if (!on) return Wait::Idle;
        if (n.ms - since < kSettleMs) return Wait::Settling;
        if (n.reloading) return Wait::Reload;   // before Event: its line goes up after the reload's
        if (n.inEvent) return Wait::Event;
        if (!n.pagesSafe) return Wait::Page;
        on = false;
        return Wait::Run;
    }
};

// What became of the outfit that came with the reload.
enum class Look { None, Loaded, NeedsRestart };

inline constexpr char kRestartText[] = "outfit saved - restart the game to see it";

// The line on screen when a reload or a look refresh ends. A swapped model and an outfit that
// needs a restart both ask the player for something, so neither may be covered by "new mods
// listed", which is what used to happen. The restart covers the model too.
inline const char* DoneText(Look look, bool modelSwapped) {
    if (look == Look::NeedsRestart) return kRestartText;
    if (modelSwapped)
        return look == Look::Loaded
            ? "outfit loaded - for the new model, switch bike category away and back"
            : "model swapped - switch bike category away and back";
    return look == Look::Loaded ? "outfit loaded" : "reloaded - new mods listed";
}

// How long it stays: longer when it asks for something.
inline unsigned DoneMs(Look look, bool modelSwapped) {
    return look == Look::NeedsRestart || modelSwapped ? 10000 : 4000;
}

}  // namespace lookrefresh
