// inputguards.h: the constants the hooks use are the ones in the game bytes they check, a
// world-data message is kept exactly when it fits its channel's buffer, and the per-source limit
// lets a burst through and then the refill rate.
#include "../src/inputguards.h"

#include <cstdio>
#include <vector>

static int g_failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } } while (0)

using namespace inputguards;

static int32_t I32(const uint8_t* p) { int32_t v; std::memcpy(&v, p, 4); return v; }

static std::vector<uint8_t> Msg(int32_t channel, int32_t offset, int32_t length, size_t data, int32_t block = 0) {
    std::vector<uint8_t> m(kWorldDataHead + data + 1, 0);
    const int32_t head[5] = {kWorldDataType, channel, block, offset, length};
    std::memcpy(m.data(), head, sizeof(head));
    return m;
}

// The descriptor table as beta21g has it on maryland: channel 4 is 1089 blocks of a 0x4002-byte
// buffer, channel 2 one block of 6 bytes, the others unregistered (channel 0 is filled in below\n// to test a client with no buffer for a channel).
static uint8_t g_channels[kChannels * kChannelStride];
static void Channel(int c, int32_t blocks, int32_t size) {
    std::memcpy(g_channels + c * kChannelStride + kBlocksAt, &blocks, 4);
    std::memcpy(g_channels + c * kChannelStride + kBufferSizeAt, &size, 4);
}

static bool Fits(const std::vector<uint8_t>& m, const void* const* buffers) {
    return WorldDataFits(m.data(), static_cast<int64_t>(m.size()), buffers, g_channels);
}

int main() {
    // The world-data case: lea r12, [r12 + rbp*8 + kClientChannels]; imul rbx, rbx, kChannelStride;
    // mov eax, [rbx + r15 + kRvaChannels + kBufferSizeAt].
    CHECK(kWorldData[0x29] == 0x4d && kWorldData[0x2a] == 0x8d && kWorldData[0x2b] == 0xa4 && kWorldData[0x2c] == 0xec,
          "lea r12, [r12 + rbp*8 + disp32] at +0x29");
    CHECK(static_cast<size_t>(I32(kWorldData + 0x2d)) == kClientChannels, "the channel buffers are at client+0x11F0");
    CHECK(kWorldData[0x99] == 0x48 && kWorldData[0x9a] == 0x6b && kWorldData[0x9b] == 0xdb &&
          kWorldData[0x9c] == kChannelStride, "imul rbx, rbx, stride");
    CHECK(kWorldData[0x9d] == 0x42 && kWorldData[0x9e] == 0x8b && kWorldData[0x9f] == 0x84 && kWorldData[0xa0] == 0x3b,
          "mov eax, [rbx + r15 + disp32]");
    CHECK(static_cast<uintptr_t>(I32(kWorldData + 0xa1)) == kRvaChannels + kBufferSizeAt, "the size the guard reads");
    // The connectionless handler: ecx is the peer, rdx the reader; the peer lookup copies 0x28 bytes.
    CHECK(kConnless[0x1f] == 0x8b && kConnless[0x20] == 0xf9 && kConnless[0x25] == 0x8b && kConnless[0x26] == 0xda,
          "edi = peer, rbx = reader");
    CHECK(kPeerAddr[0x46] == 0x41 && kPeerAddr[0x47] == 0xb8 && static_cast<size_t>(I32(kPeerAddr + 0x48)) == kPeerAddrBytes,
          "the peer's address is 0x28 bytes");

    uint8_t buf4[1], buf2[1];
    const void* buffers[kChannels] = {nullptr, nullptr, buf2, nullptr, buf4};
    Channel(4, 1089, 0x4002);
    Channel(2, 1, 6);
    Channel(0, 1089, 0x4002);   // registered, but this client has no buffer for it
    CHECK(Fits(Msg(4, 0, 16, 16, 1088), buffers), "the last block fits");
    CHECK(!Fits(Msg(4, 0, 16, 16, 1089), buffers), "a block past the last");
    CHECK(!Fits(Msg(4, 0, 16, 16, -1), buffers), "a negative block");
    CHECK(!Fits(Msg(2, 0, 4, 4, 1), buffers), "channel 2 has one block");
    CHECK(Fits(Msg(4, 0, 1363, 1363), buffers), "a full first fragment fits");
    CHECK(Fits(Msg(4, 0x4002 - 10, 10, 10), buffers), "a fragment ending on the last byte fits");
    CHECK(!Fits(Msg(4, 0x4002 - 10, 11, 11), buffers), "one byte past the buffer does not");
    CHECK(Fits(Msg(2, 0, 6, 6), buffers), "channel 2's whole buffer fits");
    CHECK(!Fits(Msg(2, 0, 7, 7), buffers), "channel 2 is sized by its own allocation, not channel 4's");
    CHECK(!Fits(Msg(0, 0, 16, 16), buffers), "a channel with no buffer");
    CHECK(!Fits(Msg(5, 0, 16, 16), buffers), "a channel past the last");
    CHECK(!Fits(Msg(-1, 0, 16, 16), buffers), "a negative channel");
    CHECK(!Fits(Msg(4, -16, 16, 16), buffers), "a negative offset");
    CHECK(!Fits(Msg(4, 0, -1, 0), buffers), "a negative length");
    CHECK(!Fits(Msg(4, 0x7FFFFF00, 0x200, 16), buffers), "offset + length past INT32_MAX");
    std::vector<uint8_t> shortData = Msg(4, 0, 16, 8);
    CHECK(!Fits(shortData, buffers), "length says more data than the message holds");
    std::vector<uint8_t> noFlag = Msg(4, 0, 16, 16);
    noFlag.pop_back();
    CHECK(!Fits(noFlag, buffers), "no last flag after the data");
    CHECK(!WorldDataFits(noFlag.data(), 19, buffers, g_channels), "a header cut short");

    // Source keys: IPv4 maps to ::ffff:a.b.c.d with the port left out; IPv6 is its address.
    uint8_t v4[kPeerAddrBytes] = {2, 0, 0x1F, 0x90, 203, 0, 113, 7};
    uint8_t v4OtherPort[kPeerAddrBytes] = {2, 0, 0x1F, 0x91, 203, 0, 113, 7};
    uint8_t key[16], key2[16];
    SourceKey(v4, key);
    SourceKey(v4OtherPort, key2);
    const uint8_t mapped[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 203, 0, 113, 7};
    CHECK(std::memcmp(key, mapped, 16) == 0, "IPv4 as a mapped address");
    CHECK(std::memcmp(key, key2, 16) == 0, "the port is not part of the key");
    uint8_t v6[kPeerAddrBytes] = {23, 0, 0x1F, 0x90, 0, 0, 0, 0};
    for (int i = 0; i < 16; ++i) v6[8 + i] = static_cast<uint8_t>(0x20 + i);
    SourceKey(v6, key2);
    CHECK(std::memcmp(key2, v6 + 8, 16) == 0, "IPv6 is sin6_addr");

    // The limit: the burst, then nothing, then the refill rate; other sources are unaffected.
    static SourceLimit limit;
    int allowed = 0;
    for (int i = 0; i < 100; ++i) allowed += limit.Allow(key, 1000);
    CHECK(allowed == static_cast<int>(SourceLimit::kBurst), "a burst of kBurst, then dropped");
    CHECK(!limit.Allow(key, 1000 + 1000 / static_cast<int>(SourceLimit::kPerSecond) - 1), "no token before 1/rate");
    CHECK(limit.Allow(key, 1000 + 1000 / static_cast<int>(SourceLimit::kPerSecond) + 1), "one token after 1/rate");
    CHECK(limit.Allow(key2, 1000), "another address has its own bucket");
    allowed = 0;
    for (int i = 0; i < 100; ++i) allowed += limit.Allow(key, 1000 + 60000);
    CHECK(allowed == static_cast<int>(SourceLimit::kBurst), "a full burst again after a quiet minute, no more");
    // The table is fixed: kSources newer addresses push a drained one out, and it starts afresh
    // with a full burst (kept, it would have refilled only a few tokens by then).
    for (int i = 0; i < 100; ++i) limit.Allow(key, 70000);
    for (size_t i = 0; i < SourceLimit::kSources; ++i) {
        uint8_t other[16] = {0xfd};
        std::memcpy(other + 8, &i, sizeof(i));
        limit.Allow(other, 70001 + i);
    }
    allowed = 0;
    for (int i = 0; i < 100; ++i) allowed += limit.Allow(key, 70300);
    CHECK(allowed == static_cast<int>(SourceLimit::kBurst), "an evicted address gets a fresh bucket");

    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("inputguards: all checks passed\n");
    return 0;
}
