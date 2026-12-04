// displayinput.h - the cursor and keys on a display, from the game to MXB App.
//
// When the rider uses a screen with the mouse (the floating screen, display channel 5), the game
// writes each move, click, wheel notch, key and typed character, with where it landed on the
// picture (u, v: 0..1 from the top left, as the rows in displayfeed.h run), into the block
// `Local\FrostModDisplayInput`. Whichever side opens it first creates it; the game is the only
// writer. Event n goes in slot n % kSlots under its own seqlock (odd while written, then
// 2 * (n + 1)), and the header's count goes to n + 1 after that, so a reader that fell more than
// kSlots behind skips ahead and never reads a half-written slot.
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
/// block nobody has written to yet.
inline void Push(uint8_t* base, const Event& e) {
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
}

}  // namespace displayinput
