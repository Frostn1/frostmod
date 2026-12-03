// The display channels' block (src/displayfeed.h): the layout MXB App writes, and what the reader
// takes and refuses. Pure C++, runs anywhere.

#include "../src/displayfeed.h"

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

using namespace displayfeed;

int main() {
    std::vector<uint8_t> block(kBytes, 0);
    std::vector<uint8_t> out;
    int w = 0, h = 0;
    CHECK(!Valid(block.data(), block.size()), "an empty block isn't one");
    CHECK(Read(block.data(), block.size(), 1, 0, out, w, h) == 0, "nothing to read yet");

    std::vector<uint8_t> f(64 * 32 * 4);
    for (size_t i = 0; i < f.size(); ++i) f[i] = uint8_t(i * 7);
    CHECK(Write(block.data(), block.size(), 3, f.data(), 64, 32, 1234, 99), "a frame goes in");
    CHECK(Valid(block.data(), block.size()), "the header is written with it");
    const uint32_t s = Read(block.data(), block.size(), 3, 0, out, w, h);
    CHECK(s == 2 && w == 64 && h == 32 && out == f, "read back whole, count 2 (got %u)", s);
    CHECK(Read(block.data(), block.size(), 3, s, out, w, h) == 0, "the same frame isn't new");
    CHECK(Read(block.data(), block.size(), 1, 0, out, w, h) == 0, "other channels stay empty");

    // A writer half way through (odd count) is skipped.
    auto* seq = reinterpret_cast<std::atomic<uint32_t>*>(block.data() + ChannelOffset(3));
    seq->store(5);
    CHECK(Read(block.data(), block.size(), 3, 0, out, w, h) == 0, "a frame in flight is skipped");
    CHECK(Write(block.data(), block.size(), 3, f.data(), 64, 32), "a writer recovers from a dead one");
    CHECK((seq->load() & 1) == 0 && Read(block.data(), block.size(), 3, 0, out, w, h) != 0, "and the frame reads");

    // Bad sizes are refused on both sides.
    CHECK(!Write(block.data(), block.size(), 3, f.data(), kMaxW + 1, 1), "too wide");
    CHECK(!Write(block.data(), block.size(), 9, f.data(), 1, 1), "no channel 9");
    uint32_t big = 9999;
    std::memcpy(block.data() + ChannelOffset(3) + 4, &big, 4);
    seq->store(seq->load() + 2);
    CHECK(Read(block.data(), block.size(), 3, 0, out, w, h) == 0, "a size past the block is refused");
    CHECK(ChannelOffset(1) == 32 && ChannelOffset(2) == 32 + 32 + 512 * 256 * 4, "channel offsets are the contract");

    // Presses survive the app's frames: the writer leaves the counters alone.
    Press(block.data(), kNext);
    Press(block.data(), kNext);
    Press(block.data(), kPrev);
    CHECK(Write(block.data(), block.size(), 1, f.data(), 64, 32), "a frame after the presses");
    CHECK(Presses(block.data(), kNext) == 2 && Presses(block.data(), kPrev) == 1, "presses kept (got %u, %u)",
          Presses(block.data(), kNext), Presses(block.data(), kPrev));
    uint32_t at20 = 0;
    std::memcpy(&at20, block.data() + 20, 4);
    CHECK(at20 == 2, "next presses sit at byte 20, the contract");

    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("displayfeed: all passed\n");
    return 0;
}
