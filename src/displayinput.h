// displayinput.h - the cursor and keys on a display, from the game to MXB App.
//
// When the rider uses a screen with the mouse (the floating screen, display channel 5), the game
// writes each move, click, wheel notch, key and typed character, with where it landed on the
// picture (u, v: 0..1 from the top left, as the rows in displayfeed.h run), into the block
// `Local\FrostModDisplayInput`. Whichever side opens it first creates it; the game is the only
// writer. Event n goes in slot n % kSlots under its own seqlock (odd while written, then
// 2 * (n + 1)), and the header's count goes to n + 1 after that, so a reader that fell more than
// kSlots behind skips ahead and never reads a half-written slot. Typed keys and text are wiped
// from the block a moment after they are written (Wipe): nothing typed stays in it.
//
// KeyGate is the other way: what the game's own keyboard still reads while the screen is used.
//
// A wire contract with MXB App's reader: fixed offsets, little-endian. No Win32 here, so
// tests/displayinput_test.cpp runs in CI.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace displayinput {

constexpr char kMappingName[] = "Local\\FrostModDisplayInput";
constexpr uint32_t kMagic = 0x4E494446;   // "FDIN"
constexpr uint32_t kVersion = 1;
constexpr uint32_t kSlots = 256;

enum Kind : uint16_t { kMove = 1, kDown = 2, kUp = 3, kWheel = 4, kKeyDown = 5, kKeyUp = 6, kText = 7 };
enum Mods : uint8_t { kShift = 1, kCtrl = 2, kAlt = 4 };

struct Header {
    uint32_t magic, version, count, capacity;
};
struct Event {
    uint32_t seq;
    uint16_t channel;   // 1..8: frost_custom<n>
    uint16_t kind;
    float u, v;
    uint8_t button;     // 0 left, 1 right, 2 middle
    uint8_t mods;
    uint16_t vk;        // Windows virtual-key code
    int16_t wheel;      // 120 a notch, + away from the rider
    uint16_t reserved;
    char text[40];      // UTF-8, NUL padded
};
static_assert(sizeof(Header) == 16, "input header moved - update MXB App's reader");
static_assert(sizeof(Event) == 64 && offsetof(Event, u) == 8 && offsetof(Event, button) == 16 &&
                  offsetof(Event, wheel) == 20 && offsetof(Event, text) == 24,
              "input event moved - update MXB App's reader");
constexpr size_t kBytes = sizeof(Header) + kSlots * sizeof(Event);

/// The writer's side: event `e` (its seq ignored) as the next one. Fills in the header of a
/// block nobody has written to yet. Returns the event's number.
inline uint32_t Push(uint8_t* base, const Event& e) {
    auto* cnt = reinterpret_cast<std::atomic<uint32_t>*>(base + offsetof(Header, count));
    if (std::memcmp(base, &kMagic, 4) != 0) {
        const uint32_t hd[2] = {kMagic, kVersion};
        std::memcpy(base, hd, sizeof(hd));
        std::memcpy(base + offsetof(Header, capacity), &kSlots, 4);
    }
    const uint32_t n = cnt->load(std::memory_order_relaxed);
    uint8_t* slot = base + sizeof(Header) + size_t(n % kSlots) * sizeof(Event);
    auto* seq = reinterpret_cast<std::atomic<uint32_t>*>(slot);
    seq->store(2 * n + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(slot + 4, reinterpret_cast<const uint8_t*>(&e) + 4, sizeof(Event) - 4);
    seq->store(2 * (n + 1), std::memory_order_release);
    cnt->store(n + 1, std::memory_order_release);
    return n;
}

/// Takes event `n` back out (a typed key or text, once the reader has had time to read it),
/// unless a later event already has its slot. Its seq goes to 0 first, so a reader copying the
/// slot right now drops it.
inline void Wipe(uint8_t* base, uint32_t n) {
    uint8_t* slot = base + sizeof(Header) + size_t(n % kSlots) * sizeof(Event);
    auto* seq = reinterpret_cast<std::atomic<uint32_t>*>(slot);
    if (seq->load(std::memory_order_relaxed) != 2 * (n + 1)) return;
    seq->store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::memset(slot + 4, 0, sizeof(Event) - 4);
}

/// The game's own DirectInput keyboard while the screen is used (\): the game reads no key but
/// Esc and key ups, and not Esc either while the page has the focus. An Esc pressed into the page
/// stays the page's until it comes up, so dropping the focus on it doesn't pause the race on the way.
struct KeyGate {
    static constexpr uint8_t kDikEscape = 0x01;
    bool escToPage = false;

    bool Keep(uint8_t dik, bool down, bool focus) {
        if (dik != kDikEscape) return !down;   // an up lets go of a key held when \ went on
        if (down && focus) escToPage = true;
        const bool keep = !escToPage;
        if (!down) escToPage = false;
        return keep;
    }
    /// GetDeviceState: the 256 DIK bytes, high bit set while held.
    void State(uint8_t* keys, bool focus) {
        for (int k = 0; k < 256; ++k)
            if (!Keep((uint8_t)k, (keys[k] & 0x80) != 0, focus)) keys[k] = 0;
    }
    /// GetDeviceData: `n` buffered key events (dwOfs the DIK code, dwData's high bit down), the
    /// kept ones packed to the front. Returns how many are kept.
    template <class Obj> uint32_t Data(Obj* ev, uint32_t n, bool focus) {
        uint32_t out = 0;
        for (uint32_t i = 0; i < n; ++i)
            if (Keep((uint8_t)ev[i].dwOfs, (ev[i].dwData & 0x80) != 0, focus)) ev[out++] = ev[i];
        return out;
    }
};

}  // namespace displayinput
