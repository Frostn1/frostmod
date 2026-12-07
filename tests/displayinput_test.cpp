// src/displayinput.h: the cursor block MXB App reads, read here the way the contract says to.
#include "../src/displayinput.h"

#include <cstdio>
#include <vector>

static int g_failures = 0;
#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            ++g_failures;                                                       \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                    \
            std::printf(__VA_ARGS__);                                           \
            std::printf("\n  (%s)\n", #cond);                                   \
        }                                                                       \
    } while (0)

using namespace displayinput;

// The reader's rule: event n is in slot n % capacity, and whole only while its seq is 2 * (n + 1).
static bool ReadEvent(const uint8_t* base, uint32_t n, Event& e) {
    std::memcpy(&e, base + 16 + size_t(n % kSlots) * 64, sizeof(e));
    return e.seq == 2 * (n + 1);
}

int main() {
    std::vector<uint8_t> block(kBytes, 0);
    uint8_t* b = block.data();
    for (uint32_t i = 0; i < 300; ++i) {
        Event e{};
        e.channel = 5; e.kind = kMove; e.u = i / 300.0f; e.v = 0.25f;
        if (i == 299) { e.kind = kText; std::memcpy(e.text, "hi", 3); }
        Push(b, e);
    }
    Header h;
    std::memcpy(&h, b, sizeof(h));
    CHECK(h.magic == 0x4E494446 && h.version == 1 && h.capacity == 256, "header %08x v%u cap %u", h.magic, h.version,
          h.capacity);
    CHECK(h.count == 300, "count %u: every event written", h.count);
    Event e;
    CHECK(ReadEvent(b, 299, e) && e.kind == kText && std::strcmp(e.text, "hi") == 0 && e.channel == 5,
          "the last event whole in slot 43");
    CHECK(ReadEvent(b, 256, e) && e.u == 256 / 300.0f, "slot 0 holds event 256 after the wrap");
    CHECK(!ReadEvent(b, 0, e), "event 0 is gone: its slot was written over");
    CHECK(ReadEvent(b, 44, e) && !ReadEvent(b, 44 + 256, e), "slot 44 still holds event 44, not one not yet written");

    // Typed text wiped once read: gone from the slot, and a reader skips the slot.
    {
        std::vector<uint8_t> w(kBytes, 0);
        Event t{};
        t.channel = 5; t.kind = kText; std::memcpy(t.text, "pw", 3);
        const uint32_t n = Push(w.data(), t);
        Wipe(w.data(), n);
        Event r;
        CHECK(!ReadEvent(w.data(), n, r), "a wiped event is not read");
        CHECK(r.text[0] == 0 && r.channel == 0, "the wiped slot holds no text");
        for (uint32_t i = 0; i < kSlots; ++i) Push(w.data(), t);
        Wipe(w.data(), n);
        CHECK(ReadEvent(w.data(), n + kSlots, r) && std::strcmp(r.text, "pw") == 0,
              "wiping an old event leaves the newer one in its slot");
    }

    // The game's keyboard while the screen is used: only Esc, and not one typed into the page.
    {
        KeyGate g;
        uint8_t keys[256] = {};
        keys[0x11] = 0x80; keys[0x2B] = 0x80; keys[0x01] = 0x80;   // W, \, Esc
        g.State(keys, false);
        CHECK(keys[0x11] == 0 && keys[0x2B] == 0, "W and the backslash never reach the game");
        CHECK(keys[0x01] == 0x80, "Esc off the page still pauses the race");

        KeyGate p;
        uint8_t esc[256] = {};
        esc[0x01] = 0x80;
        p.State(esc, true);
        CHECK(esc[0x01] == 0, "Esc into the page is the page's");
        esc[0x01] = 0x80;
        p.State(esc, false);
        CHECK(esc[0x01] == 0, "still held after the focus dropped on it: still the page's");
        esc[0x01] = 0;
        p.State(esc, false);
        esc[0x01] = 0x80;
        p.State(esc, false);
        CHECK(esc[0x01] == 0x80, "the next Esc off the page goes to the game");

        struct Obj { uint32_t dwOfs, dwData, dwTimeStamp, dwSequence; uintptr_t uAppData; };
        KeyGate d;
        Obj ev[] = {{0x11, 0x80, 1, 1, 0}, {0x01, 0x80, 2, 2, 0}, {0x11, 0, 3, 3, 0}, {0x01, 0, 4, 4, 0}};
        const uint32_t n = d.Data(ev, 4, false);
        CHECK(n == 3 && ev[0].dwSequence == 2 && ev[1].dwSequence == 3 && ev[2].dwSequence == 4,
              "buffered: W down dropped; Esc down, W up and Esc up kept in order (%u kept)", n);
        Obj held[] = {{0x1E, 0, 1, 1, 0}};   // throttle held when \ went on, let go while in use
        CHECK(d.Data(held, 1, true) == 1, "a key's up reaches the game, so it doesn't stick after \\");
        Obj typed[] = {{0x01, 0x80, 1, 1, 0}, {0x01, 0, 2, 2, 0}};
        CHECK(d.Data(typed, 2, true) == 0, "buffered Esc into the page: none to the game");
    }
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("displayinput: all passed\n");
    return 0;
}
