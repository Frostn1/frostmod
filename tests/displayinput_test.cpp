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
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("displayinput: all passed\n");
    return 0;
}
