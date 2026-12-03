// displayfeed.h - the display channels: pictures user code draws for frost_custom1..8 faces.
//
// MXB App creates the block (`Local\FrostModDisplays`, this Windows user only) when an extension
// with the `display.write` permission first draws, and writes one frame per channel with a
// seqlock: the count goes odd, the pixels are copied, the count goes even. The game integration
// opens the block, and each frame copies a channel whose count moved and is even,
// checks the count again after the copy, and draws it onto every frost_custom<n> face.
//
// The other way round, two counters in the header: the game adds one each time the rider
// presses a display button (] next, [ previous), and MXB App hands the presses to extensions.
// The app writes only the header's first five fields, so it never resets them.
//
// A wire contract with `crates/core/src/gamesdk/display.rs` in MXB App: 4-byte fields, a fixed
// size, rows top first, RGBA. No Win32 here, so tests/displayfeed_test.cpp runs in CI.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace displayfeed {

constexpr char kMappingName[] = "Local\\FrostModDisplays";
constexpr uint32_t kMagic = 0x50534446;   // "FDSP"
constexpr uint32_t kVersion = 1;
constexpr int kChannels = 8;
constexpr int kMaxW = 512, kMaxH = 256;

enum Button { kNext = 0, kPrev = 1 };

struct Header {
    uint32_t magic, version, channels, maxW, maxH;
    uint32_t presses[2];   // by Button; written by the game only
    uint32_t reserved;
};
struct Channel {
    uint32_t seq;        // seqlock: odd while a frame is being written, 0 before the first
    uint32_t w, h;       // this frame's size, at most kMaxW x kMaxH
    uint32_t pid;        // the writer's process
    uint64_t stampMs;    // when it was written (the writer's clock); informational
    uint32_t reserved[2];
    uint8_t rgba[size_t(kMaxW) * kMaxH * 4];
};
static_assert(sizeof(Header) == 32, "display header moved - update MXB App's writer");
static_assert(offsetof(Header, presses) == 20, "display button counters moved - update MXB App's reader");
static_assert(offsetof(Channel, rgba) == 32, "display channel header moved - update MXB App's writer");
constexpr size_t kBytes = sizeof(Header) + size_t(kChannels) * sizeof(Channel);
static_assert(kBytes == 32 + 8 * (32 + 512 * 256 * 4), "display block size moved");

inline size_t ChannelOffset(int ch) { return sizeof(Header) + size_t(ch - 1) * sizeof(Channel); }

/// True when `base` (`len` bytes) is a block this build understands.
inline bool Valid(const uint8_t* base, size_t len) {
    if (!base || len < kBytes) return false;
    Header h;
    std::memcpy(&h, base, sizeof(h));
    return h.magic == kMagic && h.version == kVersion && h.channels == uint32_t(kChannels) &&
           h.maxW == uint32_t(kMaxW) && h.maxH == uint32_t(kMaxH);
}

/// The channel's count right now (0 if the channel is out of range).
inline uint32_t Seq(const uint8_t* base, int ch) {
    if (ch < 1 || ch > kChannels) return 0;
    const auto* p = reinterpret_cast<const std::atomic<uint32_t>*>(base + ChannelOffset(ch));
    return p->load(std::memory_order_acquire);
}

/// Copies channel `ch`'s frame into `out` when its count is even, non-zero and not `last`, and
/// was the same after the copy. Gives the frame's count, or 0 when there is nothing new (or a
/// write was in flight: the next frame tries again).
inline uint32_t Read(const uint8_t* base, size_t len, int ch, uint32_t last, std::vector<uint8_t>& out, int& w,
                     int& h) {
    if (!Valid(base, len) || ch < 1 || ch > kChannels) return 0;
    const uint32_t before = Seq(base, ch);
    if (before == 0 || (before & 1) || before == last) return 0;
    const uint8_t* c = base + ChannelOffset(ch);
    uint32_t cw, chh;
    std::memcpy(&cw, c + 4, 4);
    std::memcpy(&chh, c + 8, 4);
    if (cw == 0 || chh == 0 || cw > uint32_t(kMaxW) || chh > uint32_t(kMaxH)) return 0;
    out.resize(size_t(cw) * chh * 4);
    std::memcpy(out.data(), c + 32, out.size());
    std::atomic_thread_fence(std::memory_order_acquire);
    if (Seq(base, ch) != before) return 0;
    w = int(cw), h = int(chh);
    return before;
}

/// The game's side: one press of `b`.
inline void Press(uint8_t* base, Button b) {
    reinterpret_cast<std::atomic<uint32_t>*>(base + offsetof(Header, presses) + 4 * size_t(b))
        ->fetch_add(1, std::memory_order_release);
}

/// How many times `b` has been pressed since the block was made.
inline uint32_t Presses(const uint8_t* base, Button b) {
    return reinterpret_cast<const std::atomic<uint32_t>*>(base + offsetof(Header, presses) + 4 * size_t(b))
        ->load(std::memory_order_acquire);
}

/// The writer's side, for tests and tools: one frame into channel `ch`.
inline bool Write(uint8_t* base, size_t len, int ch, const uint8_t* rgba, int w, int h, uint32_t pid = 0,
                  uint64_t stampMs = 0) {
    if (!base || len < kBytes || ch < 1 || ch > kChannels || w <= 0 || h <= 0 || w > kMaxW || h > kMaxH)
        return false;
    const uint32_t hd[5] = {kMagic, kVersion, uint32_t(kChannels), uint32_t(kMaxW), uint32_t(kMaxH)};
    std::memcpy(base, hd, sizeof(hd));   // not the press counters
    uint8_t* c = base + ChannelOffset(ch);
    auto* seq = reinterpret_cast<std::atomic<uint32_t>*>(c);
    uint32_t s = seq->load(std::memory_order_relaxed);
    if (s & 1) ++s;                                  // a writer that died mid-frame
    seq->store(s + 1, std::memory_order_release);   // odd: a frame is being written
    const uint32_t uw = uint32_t(w), uh = uint32_t(h);
    std::memcpy(c + 4, &uw, 4);
    std::memcpy(c + 8, &uh, 4);
    std::memcpy(c + 12, &pid, 4);
    std::memcpy(c + 16, &stampMs, 8);
    std::memcpy(c + 32, rgba, size_t(w) * h * 4);
    std::atomic_thread_fence(std::memory_order_release);
    seq->store(s + 2, std::memory_order_release);   // even: done
    return true;
}

}  // namespace displayfeed
