#pragma once
// inputguards.h - checks a stock dedicated server's messages get before the game parses them.
//
// Two checks, applied by FrostServer (frostserver.cpp):
//   - in the per-client message handler (one hook, shared with ridercheck.h): a world-data
//     (terrain) fragment is kept only if its channel, offset and length fit the buffer the server
//     keeps for that channel;
//   - the connectionless handler (server-list queries, challenge, join): a token bucket per
//     source address.
// A message that fails is dropped the way the game drops a type it does not handle.
//
// RVAs are beta21g's; hookutil::Code finds them in beta21f too, and each window below must match
// (rel32s and RIP displacements aside) or that hook stays off.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace inputguards {

// The game's message reader (0x283800 builds one).
struct Reader {
    const uint8_t* data;
    int32_t capacity;
    int32_t length;
    int32_t pos;
};

constexpr int32_t kWorldDataType = 0x2a;
constexpr int     kChannels      = 5;
constexpr size_t  kWorldDataHead = 20;   // type, channel, block, offset, length; then data, then a last flag

// The hub's world-data case: four i32 reads, the copy into *(client + 0x11F0 + channel*8) +
// offset, then the channel's buffer size read from its descriptor (table at kRvaChannels,
// stride 0x68): the same int the server allocates that buffer with. The descriptor's block
// count sits at +0x24 (2049x2049 terrain in 64x64 blocks: 1089, read live on beta21g).
constexpr uintptr_t kRvaWorldData   = 0x2A0747;
constexpr size_t    kClientChannels = 0x11F0;
constexpr uintptr_t kRvaChannels    = 0xA1E2D0;
constexpr size_t    kChannelStride  = 0x68;
constexpr size_t    kBlocksAt       = 0x24;
constexpr size_t    kBufferSizeAt   = 0x40;
constexpr size_t  kWorldDataLen = 0xA5;
constexpr uint8_t kWorldData[kWorldDataLen] = {
    0x48, 0x8b, 0xce, 0xe8, 0xa1, 0x2f, 0xfe, 0xff, 0x48, 0x8b, 0xce, 0x48, 0x63, 0xe8, 0xe8, 0x96,
    0x2f, 0xfe, 0xff, 0x48, 0x8b, 0xce, 0x44, 0x8b, 0xf0, 0xe8, 0x8b, 0x2f, 0xfe, 0xff, 0x48, 0x8b,
    0xce, 0x4c, 0x63, 0xe8, 0xe8, 0x80, 0x2f, 0xfe, 0xff, 0x4d, 0x8d, 0xa4, 0xec, 0xf0, 0x11, 0x00,
    0x00, 0x49, 0x8b, 0xd5, 0x48, 0x8b, 0xce, 0x44, 0x8b, 0xc8, 0x49, 0x03, 0x14, 0x24, 0x44, 0x8b,
    0xc0, 0x8b, 0xf8, 0x48, 0x8b, 0xdd, 0xe8, 0x3e, 0x2e, 0xfe, 0xff, 0x48, 0x8b, 0xce, 0xe8, 0xf6,
    0x2e, 0xfe, 0xff, 0x85, 0xc0, 0x0f, 0x84, 0x97, 0x06, 0x00, 0x00, 0x33, 0xd2, 0x48, 0x8d, 0x8c,
    0x24, 0xa0, 0x00, 0x00, 0x00, 0x44, 0x8d, 0x42, 0x58, 0xe8, 0x0b, 0xae, 0x00, 0x00, 0x41, 0xb9,
    0x58, 0x00, 0x00, 0x00, 0x4c, 0x8d, 0x05, 0x26, 0x24, 0x0a, 0x00, 0x41, 0x8d, 0x51, 0x99, 0x48,
    0x8d, 0x8c, 0x24, 0xa0, 0x00, 0x00, 0x00, 0xe8, 0x5d, 0xc2, 0xea, 0xff, 0x48, 0x8d, 0x8c, 0x24,
    0xa0, 0x00, 0x00, 0x00, 0xba, 0x02, 0x00, 0x00, 0x00, 0x48, 0x6b, 0xdb, 0x68, 0x42, 0x8b, 0x84,
    0x3b, 0x10, 0xe3, 0xa1, 0x00,
};

// int connectionless(int peer, Reader*): a datagram with no connection, its type first.
constexpr uintptr_t kRvaConnless = 0x2A0F20;
constexpr size_t  kConnlessLen = 0x2F;
constexpr uint8_t kConnless[kConnlessLen] = {
    0x48, 0x89, 0x5c, 0x24, 0x18, 0x57, 0x48, 0x81, 0xec, 0xb0, 0x0b, 0x00, 0x00, 0x48, 0x8b, 0x05,
    0x6c, 0x19, 0x0f, 0x00, 0x48, 0x33, 0xc4, 0x48, 0x89, 0x84, 0x24, 0xa0, 0x0b, 0x00, 0x00, 0x8b,
    0xf9, 0x48, 0x8b, 0xca, 0x48, 0x8b, 0xda, 0xe8, 0xa4, 0x27, 0xfe, 0xff, 0x83, 0xf8, 0x07,
};

// uint8_t peer_address(int peer, void* out): copies the peer's 0x28-byte sockaddr; 1 on success.
constexpr uintptr_t kRvaPeerAddr = 0x284500;
constexpr size_t    kPeerAddrBytes = 0x28;
constexpr size_t  kPeerAddrLen = 0x5C;
constexpr uint8_t kPeerAddr[kPeerAddrLen] = {
    0x48, 0x83, 0xec, 0x28, 0x4c, 0x8b, 0xc2, 0x8b, 0xd1, 0x48, 0x8d, 0x4c, 0x24, 0x40, 0xe8, 0xfd,
    0xf5, 0xff, 0xff, 0x85, 0xc0, 0x74, 0x11, 0xb9, 0x03, 0x01, 0x00, 0x00, 0xe8, 0x1f, 0xf6, 0xff,
    0xff, 0xb0, 0xff, 0x48, 0x83, 0xc4, 0x28, 0xc3, 0x4d, 0x85, 0xc0, 0x75, 0x11, 0xb9, 0x0d, 0x01,
    0x00, 0x00, 0xe8, 0x09, 0xf6, 0xff, 0xff, 0x32, 0xc0, 0x48, 0x83, 0xc4, 0x28, 0xc3, 0x48, 0x8b,
    0x54, 0x24, 0x40, 0x49, 0x8b, 0xc8, 0x41, 0xb8, 0x28, 0x00, 0x00, 0x00, 0x48, 0x83, 0xc2, 0x10,
    0xe8, 0x71, 0x70, 0x02, 0x00, 0xb0, 0x01, 0x48, 0x83, 0xc4, 0x28, 0xc3,
};

// Whether the world-data message at `msg` (`avail` bytes left in the reader) fits: the whole
// message is there, the channel exists and has a buffer, the block is one of the channel's, and
// offset..offset+length lies inside the buffer. `buffers` are the client's channel buffers,
// `channels` the descriptor table.
inline bool WorldDataFits(const uint8_t* msg, int64_t avail, const void* const* buffers, const uint8_t* channels) {
    if (avail < static_cast<int64_t>(kWorldDataHead)) return false;
    int32_t head[5];
    memcpy(head, msg, sizeof(head));
    const int32_t channel = head[1], block = head[2], offset = head[3], length = head[4];
    if (channel < 0 || channel >= kChannels || !buffers[channel] || block < 0 || offset < 0 || length < 0)
        return false;
    int32_t blocks, size;
    memcpy(&blocks, channels + channel * kChannelStride + kBlocksAt, 4);
    memcpy(&size, channels + channel * kChannelStride + kBufferSizeAt, 4);
    return block < blocks && int64_t{offset} + length <= size &&
           static_cast<int64_t>(kWorldDataHead) + length + 1 <= avail;
}

// The 16-byte key for a sockaddr the game hands out: IPv4 as ::ffff:a.b.c.d, so a dual-stack
// socket's mapped addresses and plain IPv4 ones share a bucket; the port is left out.
inline void SourceKey(const uint8_t* sockaddr, uint8_t (&key)[16]) {
    uint16_t family;
    memcpy(&family, sockaddr, 2);
    if (family == 2) {   // AF_INET
        memset(key, 0, 10);
        key[10] = key[11] = 0xff;
        memcpy(key + 12, sockaddr + 4, 4);
    } else {             // AF_INET6: sin6_addr at +8
        memcpy(key, sockaddr + 8, 16);
    }
}

// Connectionless datagrams per source: kBurst at once, then kPerSecond. A server-list query is
// one datagram and a join a handful, so a rider or a whole LAN behind one address never meets
// it. The table is fixed; a new source takes the slot of the one heard from longest ago.
class SourceLimit {
public:
    static constexpr double kBurst = 40;
    static constexpr double kPerSecond = 20;
    static constexpr size_t kSources = 256;

    bool Allow(const uint8_t (&key)[16], uint64_t now_ms) {
        Source* s = nullptr;
        Source* oldest = &sources_[0];
        for (Source& c : sources_) {
            if (c.seen && memcmp(c.key, key, 16) == 0) { s = &c; break; }
            if (!c.seen || (oldest->seen && c.last_ms < oldest->last_ms)) oldest = &c;
        }
        if (!s) {
            s = oldest;
            memcpy(s->key, key, 16);
            s->tokens = kBurst;
            s->last_ms = now_ms;
            s->seen = true;
        }
        s->tokens += (now_ms - s->last_ms) * kPerSecond / 1000.0;
        if (s->tokens > kBurst) s->tokens = kBurst;
        s->last_ms = now_ms;
        if (s->tokens < 1) return false;
        s->tokens -= 1;
        return true;
    }

private:
    struct Source {
        uint8_t  key[16];
        double   tokens;
        uint64_t last_ms;
        bool     seen;
    };
    Source sources_[kSources] = {};
};

}  // namespace inputguards
