// crashguards.h: the byte windows and jump targets, the texture chain rules, and every stub run
// for real, register by register, on fake game state.

#include "../src/crashguards.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>
#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define GAMECALL
#elif defined(__x86_64__)
#include <sys/mman.h>
#define GAMECALL __attribute__((ms_abi))
#endif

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

using namespace crashguards;

static int32_t Rel32(const uint8_t* b) { int32_t v; std::memcpy(&v, b, 4); return v; }

// ---- the tables ---------------------------------------------------------------------------------
static void TestTables() {
    for (size_t i = 0; i < kStubCount; ++i) {
        const StubSite& s = kStubs[i];
        CHECK(s.len >= 5 && s.len <= 16, "%s: room for the jump", s.tag);
        bool covered = false;
        for (const Window& w : s.win)
            if (w.bytes && w.rva <= s.rva && w.rva + w.len >= s.rva + s.len) covered = true;
        CHECK(covered, "%s: the patched bytes are checked first", s.tag);
        for (const Cell& c : s.cell) CHECK(!c.rva || c.dispAt + 4 == c.len, "%s: the disp ends its instruction", s.tag);
        uint8_t b[0x100];
        std::memset(b, 0xCC, sizeof(b));
        const uint64_t cell[2] = {0x7FF600011000ull, 0x7FF600011008ull};
        const size_t n = s.build(b, 0x7FF600010000ull, 0x7FF6A0000000ull, 0x7FF600012000ull, cell);
        CHECK(n <= kSlot && b[n] == 0xCC, "%s: the stub fits (%zu)", s.tag, n);
    }
    // Where each short jump in a window lands is where the stub sends the game.
    CHECK(kSortWin + 5 + (int8_t)kSortHead[4] == kSortNext, "outer test ends at the next rider");
    CHECK(kSortWin + 20 + (int8_t)kSortHead[19] == kSortSite, "no swap needed: straight to the loop's end");
    CHECK(kSortSite + 9 + (int8_t)kSortTail[8] == kSortLoop, "jl goes back to the loop");
    CHECK(kSortSite + 25 + Rel32(kSortTail + 21) == kSortWin, "and the outer jl to its test");
    CHECK(kSortSite + 9 == kSortNext && kClockSite + 6 == kClockBack, "back right after the site");
    CHECK(kAnimListWinAt + 5 + (int8_t)kAnimListWin[4] == kAnimListNone, "no model: not found");
    CHECK(kAnimListSite + 7 == kAnimListBack && kAnimListBack + 5 + (int8_t)kAnimListWin[16] == kAnimListNone, "empty list: not found");
    CHECK(kSoundSite + 10 == kSoundBack && kSoundBack + 6 + (int8_t)kSoundWin[15] == kSoundNone, "channel busy: not played");
    CHECK(kSoundSite + 7 + Rel32(kSoundWin + 3) == 0x399590, "the channel list");
    CHECK(kSoundCountAt + 7 + Rel32(kSoundCount + 3) == 0x39963C, "the channel count");
    CHECK(kAudioFreeListAt + 7 + Rel32(kAudioFreeList + 3) == 0x399590, "the close frees the same list");
    CHECK(kAudioFreeChansAt + 7 + Rel32(kAudioFreeChans + 3) == 0x3995A0, "and the channels");
    CHECK(kAudioFreeChansAt + 12 + Rel32(kAudioFreeChans + 8) == kAudioFreeListAt + 12 + Rel32(kAudioFreeList + 8), "with the same free");
    CHECK(kWeatherFn + 20 + Rel32(kWeatherWin + 16) == 0x1BB175, "a bad world index returns 1");
    CHECK(kCacheReadWinAt + 6 == kFreadAt && kFreadAt + 5 + Rel32(kCacheReadWin + 7) == 0x2AB166, "call fread");
    CHECK(kCacheReadWinAt + 19 == kCacheSite && kCacheSite + kCacheLen == kCacheBack, "the cache site");
    CHECK(kNodeSite + 8 + Rel32(kNodeWin + 8) == kNodeNone && kNodeSite + 8 == kNodeBack, "-1: no matching node");
    CHECK(kPadSite + 8 == kPadBack && kDashSite + 9 == kDashBack, "back right after the site");
    CHECK(kBikePicLoop + 31 == kBikePicSite && kBikePicSite + 10 == kBikePicDone &&
          kBikePicDone + (int8_t)kBikePicWin[40] == kBikePicLoop, "the picture loop");
    CHECK(0x2284 + kBikePicMax * 0x50 <= 0x28D8 && 0x2284 + (kBikePicMax + 1) * 0x50 > 0x28D8, "20 fit before the next field");
    CHECK(kLineFn + 7 + (int8_t)kLineWin[6] == kLineNone && kLineFn + 17 == kLineSite && kLineSite + 9 == kLineNone, "a bad line number");
    CHECK(kLineSite + 9 + Rel32(kLineWin + 22) == 0x1EC680, "and where a good one goes on");
    CHECK(kLineIdFn + 7 + (int8_t)kLineIdWin[6] == kLineIdNone && kLineIdFn + 17 == kLineIdSite && kLineIdSite + 6 == kLineIdBack, "line ids");
    CHECK(kLineFn + 14 + Rel32(kLineWin + 10) == kLineIdFn + 17 + Rel32(kLineIdWin + 13), "both read the same lines");
    CHECK(kCentreSite + 6 == kCentreBack, "the centre line");
    CHECK(kTextLineAt + sizeof(kTextLine) == kTextDrawCall + 5 &&
          kTextDrawCall + 5 + Rel32(kTextLine + sizeof(kTextLine) - 4) == kTextDrawFn, "the call that draws the text");
}

// ---- the texture chain ---------------------------------------------------------------------------
static std::vector<uint8_t> Chain(int w, int h, uint32_t block, int levels = 99) {
    std::vector<uint8_t> v;
    for (int l = 0; l < levels; ++l) {
        const uint32_t n = (uint32_t)LevelBytes(w, h, block);
        for (int i = 0; i < 4; ++i) v.push_back((uint8_t)(n >> (8 * i)));
        v.insert(v.end(), n, (uint8_t)(0x40 + l));
        if (w == 1 && h == 1) break;
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    return v;
}
static const uint8_t *g_lo, *g_hi;   // what "memory" the fake read may touch
static bool FakeRead(const uint8_t* p, uint32_t* out) {
    if (p < g_lo || p + 4 > g_hi) return false;
    std::memcpy(out, p, 4);
    return true;
}
static Upload Plan(const std::vector<uint8_t>& v, int w, int h, int mw, int mh, bool mips, uint32_t block) {
    g_lo = v.data(); g_hi = v.data() + v.size();
    return PlanUpload(v.data(), w, h, mw, mh, mips, block, FakeRead);
}

static void TestChain() {
    const int sizes[][2] = {{2048, 2048}, {1024, 256}, {4, 4}, {1, 1}, {6, 3}, {5, 1}, {4096, 1}};
    for (auto& d : sizes) for (uint32_t block : {8u, 16u}) {
        const auto v = Chain(d[0], d[1], block);
        CHECK(ChainOk(v.data(), (uint32_t)v.size(), d[0], d[1]), "whole %dx%d/%u", d[0], d[1], block);
        CHECK(Plan(v, d[0], d[1], 0, 0, true, block).what == Upload::Whole, "whole %dx%d/%u uploads as before", d[0], d[1], block);
        // Every cut that is not on a level boundary is caught, whatever the memory after it holds.
        if (v.size() < 4000)
            for (size_t cut = 0; cut < v.size(); ++cut) {
                std::vector<uint8_t> z(v.begin(), v.begin() + cut);
                g_lo = z.data(); g_hi = z.data() + z.size();
                CHECK(PlanUpload(z.data(), d[0], d[1], 0, 0, true, block, FakeRead).what != Upload::Whole, "cut at %zu", cut);
                std::vector<uint8_t> pad = z;
                pad.resize(v.size(), 0);   // what the read leaves after a short fread
                const bool boundary = [&] { size_t at = 0; while (at < cut) at += 4 + Rel32(v.data() + at); return at == cut; }();
                CHECK(cut == 0 ? !ChainOk(pad.data(), (uint32_t)pad.size(), d[0], d[1])
                               : (!boundary || !ChainOk(pad.data(), (uint32_t)pad.size(), d[0], d[1])), "zero-filled from %zu", cut);
            }
    }
    auto v = Chain(256, 256, 8);
    CHECK(!ChainOk(nullptr, 100, 4, 4) && !ChainOk(v.data(), 0, 256, 256) && !ChainOk(v.data(), 3, 256, 256), "nothing there");
    CHECK(!ChainOk(v.data(), (uint32_t)v.size(), 128, 256), "another texture's size");
    CHECK(ChainOk(Chain(256, 256, 8, 1).data(), (uint32_t)Chain(256, 256, 8, 1).size(), 256, 256), "one level, no mips");
    auto junk = v; junk[4 + LevelBytes(256, 256, 8)] ^= 0x55;     // level 1's size
    CHECK(!ChainOk(junk.data(), (uint32_t)junk.size(), 256, 256), "one wrong size");
    Upload u = Plan(junk, 256, 256, 0, 0, true, 8);
    CHECK(u.what == Upload::OneLevel && u.at == 0 && u.w == 256 && u.h == 256 && u.badLevel == 1, "level 0 is still good");
    u = Plan(junk, 256, 256, 128, 128, true, 8);
    CHECK(u.what == Upload::StandIn && u.badLevel == 1, "the good level is over the size limit: nothing to upload");
    CHECK(Plan(junk, 256, 256, 0, 0, false, 8).what == Upload::Whole, "without mips level 1 is never read");
    auto three = Chain(256, 128, 16); three[2 * 4 + LevelBytes(256, 128, 16) + LevelBytes(128, 64, 16) + 3] = 0x7f;
    u = Plan(three, 256, 128, 128, 0, true, 16);
    CHECK(u.what == Upload::StandIn, "maxH 0 with maxW set lets nothing through, as in the game");
    u = Plan(three, 256, 128, 128, 128, true, 16);
    CHECK(u.what == Upload::OneLevel && u.w == 128 && u.h == 64 && u.at == 4 + LevelBytes(256, 128, 16) && u.badLevel == 2, "first level under the limit");
    CHECK(PlanUpload(nullptr, 4, 4, 0, 0, true, 8, FakeRead).what == Upload::StandIn, "no data");
    CHECK(PlanUpload(nullptr, 0, 4, 0, 0, true, 8, FakeRead).what == Upload::Whole, "no size: the game does nothing itself");
    for (uint32_t block : {8u, 16u}) {
        const uint8_t* s = StandInData(block);
        CHECK((uint32_t)Rel32(s) == block && s[4 + block - 8] == 0x10 && s[4 + block - 7] == 0x84, "the stand-in is one grey block");
        CHECK(ChainOk(s, 4 + block, 4, 4), "in the upload's own layout");
    }
    CHECK(UploadBlock(0) == 8 && UploadBlock(1) == 8 && UploadBlock(2) == 16 && UploadBlock(3) == 0 && UploadBlock(-1) == 0, "formats");
    CHECK(BlockBytes(4, 4, 1) == 8 && BlockBytes(5, 4, 1) == 16 && BlockBytes(4, 4, 4) == 16 && BlockBytes(4, 4, 2) == 16 &&
          BlockBytes(1, 1, 0) == 8 && BlockBytes(0, 4, 1) == 0 && BlockBytes(-4, 4, 1) == 0 && BlockBytes(4, 4, 0x81) == 8, "compressor output");
}

#ifdef GAMECALL
// ---- the stubs, run --------------------------------------------------------------------------------
// The harness loads every register and 0x380 bytes of stack from Regs, jumps to the stub, and
// stores them all again at whichever of the game's addresses the stub jumped to.
struct Regs {
    uint64_t rax, rcx, rdx, rbx, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15;
    float xmm0[4], xmm1[4];
    uint64_t exit, entry, rsp;
    uint8_t frame[0x380];
};
static_assert(offsetof(Regs, exit) == 0x98 && offsetof(Regs, rsp) == 0xa8 && offsetof(Regs, frame) == 0xb0, "the harness's layout");
static const uint8_t kEnter[] = {
    0x53, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xec, 0x08,
    0x04, 0x00, 0x00, 0x48, 0x89, 0x8c, 0x24, 0x00, 0x04, 0x00, 0x00, 0x48, 0x8d, 0xb1, 0xb0, 0x00,
    0x00, 0x00, 0x48, 0x89, 0xe7, 0x48, 0x89, 0xc8, 0xb9, 0x70, 0x00, 0x00, 0x00, 0xf3, 0x48, 0xa5,
    0x48, 0x89, 0xa0, 0xa8, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x50, 0x10, 0x48, 0x8b, 0x58, 0x18, 0x48,
    0x8b, 0x68, 0x20, 0x48, 0x8b, 0x70, 0x28, 0x48, 0x8b, 0x78, 0x30, 0x4c, 0x8b, 0x40, 0x38, 0x4c,
    0x8b, 0x48, 0x40, 0x4c, 0x8b, 0x50, 0x48, 0x4c, 0x8b, 0x58, 0x50, 0x4c, 0x8b, 0x60, 0x58, 0x4c,
    0x8b, 0x68, 0x60, 0x4c, 0x8b, 0x70, 0x68, 0x4c, 0x8b, 0x78, 0x70, 0x0f, 0x10, 0x40, 0x78, 0x0f,
    0x10, 0x88, 0x88, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x88, 0xa0, 0x00, 0x00, 0x00, 0x48, 0x89, 0x8c,
    0x24, 0xf8, 0x03, 0x00, 0x00, 0x48, 0x8b, 0x48, 0x08, 0x48, 0x8b, 0x00, 0xff, 0xa4, 0x24, 0xf8,
    0x03, 0x00, 0x00,
};
static const uint8_t kLeave[] = {
    0x48, 0x87, 0x04, 0x24, 0x51, 0x48, 0x8b, 0x8c, 0x24, 0x10, 0x04, 0x00, 0x00, 0x48, 0x89, 0x81,
    0x98, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x44, 0x24, 0x08, 0x48, 0x89, 0x01, 0x48, 0x8b, 0x04, 0x24,
    0x48, 0x89, 0x41, 0x08, 0x48, 0x89, 0x51, 0x10, 0x48, 0x89, 0x59, 0x18, 0x48, 0x89, 0x69, 0x20,
    0x48, 0x89, 0x71, 0x28, 0x48, 0x89, 0x79, 0x30, 0x4c, 0x89, 0x41, 0x38, 0x4c, 0x89, 0x49, 0x40,
    0x4c, 0x89, 0x51, 0x48, 0x4c, 0x89, 0x59, 0x50, 0x4c, 0x89, 0x61, 0x58, 0x4c, 0x89, 0x69, 0x60,
    0x4c, 0x89, 0x71, 0x68, 0x4c, 0x89, 0x79, 0x70, 0x0f, 0x11, 0x41, 0x78, 0x0f, 0x11, 0x89, 0x88,
    0x00, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x10, 0x48, 0x89, 0xe6, 0x48, 0x8d, 0xb9, 0xb0, 0x00, 0x00,
    0x00, 0xb9, 0x70, 0x00, 0x00, 0x00, 0xf3, 0x48, 0xa5, 0x48, 0x81, 0xc4, 0x08, 0x04, 0x00, 0x00,
    0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5f, 0x5e, 0x5d, 0x5b, 0xc3,
};

static uint8_t* ExecPage(size_t n) {
#ifdef _WIN32
    return (uint8_t*)VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
    void* p = mmap(nullptr, n, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : (uint8_t*)p;
#endif
}

struct Rig {
    uint8_t* mem;
    uint64_t base;      // so that base + an RVA near `site` is inside mem
    uint32_t* hits;
    uint8_t* stub;
    explicit Rig(uint32_t site) {
        mem = ExecPage(0x5000);
        std::memset(mem, 0xCC, 0x5000);
        base = (uint64_t)(uintptr_t)mem + 0x1000 - (site & ~0xFFFu);
        hits = (uint32_t*)(mem + 0x4000);
        *hits = 0;
        stub = mem + 0x100;
        std::memcpy(mem + 0x200, kEnter, sizeof(kEnter));
        std::memcpy(mem + 0x300, kLeave, sizeof(kLeave));
    }
    void Exit(uint32_t rva) {   // call leave: the return address says which exit it was
        uint8_t* p = (uint8_t*)(uintptr_t)(base + rva);
        const int32_t d = (int32_t)(mem + 0x300 - (p + 5));
        p[0] = 0xE8;
        std::memcpy(p + 1, &d, 4);
    }
    uint32_t Run(Regs& r) {
        r.entry = (uint64_t)(uintptr_t)stub;
#ifdef _WIN32
        FlushInstructionCache(GetCurrentProcess(), mem, 0x5000);
#endif
        ((void(GAMECALL*)(Regs*))(void*)(mem + 0x200))(&r);
        return (uint32_t)(r.exit - 5 - base);
    }
    uint64_t Counter() const { return (uint64_t)(uintptr_t)hits; }
};
static Regs Fresh() {
    Regs r;
    std::memset(&r, 0, sizeof(r));
    uint64_t* g = &r.rax;
    for (int i = 0; i < 15; ++i) g[i] = 0x1111111100000000ull + i;
    for (int i = 0; i < 0x380; ++i) r.frame[i] = (uint8_t)(i * 7);
    return r;
}
/// Whatever is not in `may` (bit i = register i) came back as it went in, and so did the stack.
static void Kept(const char* what, const Regs& a, const Regs& b, uint32_t may) {
    const uint64_t *x = &a.rax, *y = &b.rax;
    for (int i = 0; i < 15; ++i) CHECK((may >> i & 1) || x[i] == y[i], "%s: register %d changed", what, i);
}
enum { RAX = 1, RCX = 2, RDX = 4, RBP = 16, RSI = 32, R8 = 128, R9 = 256, R10 = 512, R11 = 1024, R14 = 8192 };

static void TestSort() {
    Rig rig(kSortSite);
    BuildSort(rig.stub, (uintptr_t)rig.stub, rig.base, rig.Counter(), nullptr);
    rig.Exit(kSortLoop); rig.Exit(kSortNext);
    // Learn the stack pointer the harness gives the stub, then walk the inner loop as the game does.
    Regs probe = Fresh();
    probe.r8 = 3; probe.rcx = 0;
    rig.Run(probe);
    for (int riders = 2; riders <= 50; ++riders)
        for (int outer = 0; outer + 1 < riders; ++outer) {
            Regs r = Fresh();
            r.r8 = 0xABCD000000000000ull | (uint32_t)riders;           // only the low half is the count
            r.r15 = (uint64_t)outer + 1;
            uint64_t rcx = probe.rsp + 0x60 + 16ull * (outer + 1);     // the entry after this one
            int visited = 0;
            uint32_t at = kSortLoop;
            while (at == kSortLoop && visited <= riders) {
                ++visited;                                             // the game compares, maybe swaps
                r.rcx = rcx;
                const Regs in = r;
                at = rig.Run(r);
                CHECK(r.rsp == probe.rsp, "the same stack every time");
                CHECK(r.rcx == rcx + 16, "one entry on");
                Kept("sort", in, r, RAX | RCX | R10);
                rcx = r.rcx;
            }
            CHECK(at == kSortNext && visited == riders - 1 - outer, "%d riders, rider %d: %d compared", riders, outer, visited);
        }
}

static void TestClock() {
    Rig rig(kClockSite);
    BuildClock(rig.stub, (uintptr_t)rig.stub, rig.base, rig.Counter(), nullptr);
    rig.Exit(kClockBack);
    const struct { int32_t time, length; int32_t rem; float div; uint32_t hits; } t[] = {
        {1234, 100, 34, 100.0f, 0}, {-7, 5, -2, 5.0f, 0}, {5, 0, 0, 1.0f, 1}, {INT32_MIN, -1, 0, 1.0f, 2}, {9, -3, 0, 1.0f, 3},
    };
    for (auto& c : t) {
        Regs r = Fresh();
        r.rax = (uint32_t)c.time; r.rcx = (uint32_t)c.length;
        std::memcpy(r.xmm0, &c.length, 4);                             // movd xmm0, ecx
        const Regs in = r;
        CHECK(rig.Run(r) == kClockBack, "back in the preview");
        CHECK((int32_t)r.rdx == c.rem && r.xmm0[0] == c.div && *rig.hits == c.hits, "%d %% %d", c.time, c.length);
        Kept("clock", in, r, RAX | RDX);
    }
}

static void TestAnimList() {
    Rig rig(kAnimListSite);
    BuildAnimList(rig.stub, (uintptr_t)rig.stub, rig.base, rig.Counter(), nullptr);
    rig.Exit(kAnimListBack); rig.Exit(kAnimListNone);
    uint64_t model[0x40] = {};
    Regs r = Fresh();
    r.rax = (uint64_t)(uintptr_t)model;
    Regs in = r;
    CHECK(rig.Run(r) == kAnimListNone && *rig.hits == 1, "no list: not found");
    Kept("anim list", in, r, RAX);
    model[0x1f0 / 8] = 0x5555;
    r.rax = (uint64_t)(uintptr_t)model;
    in = r;
    CHECK(rig.Run(r) == kAnimListBack && r.rax == 0x5555 && *rig.hits == 1, "a list: read as before");
    Kept("anim list", in, r, RAX);
}

static void TestSound() {
    Rig rig(kSoundSite);
    uint64_t* list = (uint64_t*)(rig.mem + 0x4100);
    int32_t* count = (int32_t*)(rig.mem + 0x4110);
    const uint64_t cell[2] = {(uint64_t)(uintptr_t)list, (uint64_t)(uintptr_t)count};
    BuildSound(rig.stub, (uintptr_t)rig.stub, rig.base, rig.Counter(), cell);
    rig.Exit(kSoundBack); rig.Exit(kSoundNone);
    uint64_t entry[2] = {0x7777, 0};
    auto go = [&](const void* l, int32_t n) {
        *list = (uint64_t)(uintptr_t)l; *count = n;
        Regs r = Fresh();
        const Regs in = r;
        const uint32_t at = rig.Run(r);
        Kept("sound", in, r, RAX | RSI | R11);
        if (at == kSoundBack) CHECK(r.rsi == 0x7777 && r.r11 == (uint64_t)(uintptr_t)l, "the list and its first channel, as the game loads them");
        return at;
    };
    CHECK(go(entry, 32) == kSoundBack && *rig.hits == 0, "channels: played as before");
    CHECK(go((const void*)8, 0) == kSoundNone && *rig.hits == 1, "none: the list is never read");
    CHECK(go((const void*)8, -1) == kSoundNone && *rig.hits == 2, "a negative count is none");
    CHECK(go(nullptr, 32) == kSoundNone && *rig.hits == 3, "no list");
}

static void TestNode() {
    Rig rig(kNodeSite);
    BuildNode(rig.stub, (uintptr_t)rig.stub, rig.base, rig.Counter(), nullptr);
    rig.Exit(kNodeBack); rig.Exit(kNodeNone);
    uint64_t model[4] = {0, 0, 0xFFFFFFFF00000003ull, 0x1234};   // [+0x10] three nodes, [+0x18] the nodes
    auto go = [&](int32_t node, const void* m) {
        Regs r = Fresh();
        r.rax = (uint64_t)(int64_t)node; r.r13 = (uint64_t)(uintptr_t)m;
        const Regs in = r;
        const uint32_t at = rig.Run(r);
        Kept("node", in, r, 0);
        return at;
    };
    CHECK(go(0, model) == kNodeBack && go(2, model) == kNodeBack && *rig.hits == 0, "nodes it has");
    CHECK(go(-1, model) == kNodeNone && *rig.hits == 0, "no matching node: the game's own answer, not counted");
    CHECK(go(3, model) == kNodeNone && *rig.hits == 1 && go(900, model) == kNodeNone && *rig.hits == 2, "nodes it does not");
    CHECK(go(0, nullptr) == kNodeNone && *rig.hits == 3, "no model");
    model[3] = 0;
    CHECK(go(0, model) == kNodeNone && *rig.hits == 4, "no nodes");
}

static void TestPad() {
    Rig rig(kPadSite);
    int32_t disp; std::memcpy(&disp, kPadWin + 4, 4);
    const uint64_t cell[2] = {(uint64_t)(int64_t)disp, 0};
    BuildPad(rig.stub, (uintptr_t)rig.stub, rig.base, rig.Counter(), cell);
    rig.Exit(kPadBack); rig.Exit(kPadNext);
    uint64_t devs[2] = {0x4444, 0};
    for (int i = 0; i < 2; ++i) {
        Regs r = Fresh();
        r.r15 = (uint64_t)(uintptr_t)devs - (uint64_t)(int64_t)disp; r.rdi = 8ull * (uint64_t)i;
        const Regs in = r;
        const uint32_t at = rig.Run(r);
        CHECK(at == (i ? kPadNext : kPadBack) && r.rcx == devs[i] && *rig.hits == (uint32_t)i, "device %d", i);
        Kept("pad", in, r, RCX);
    }
}

static void TestDash() {
    Rig rig(kDashSite);
    BuildDash(rig.stub, (uintptr_t)rig.stub, rig.base, rig.Counter(), nullptr);
    rig.Exit(kDashBack); rig.Exit(kDashEnd);
    uint64_t sheet[4] = {0, 640, 64, 0x9999};                    // [+8] 640 wide, [+0x18] pixels
    auto go = [&](int32_t frame, int32_t width) {
        Regs r = Fresh();
        r.r14 = (uint64_t)(uintptr_t)sheet; r.r11 = (uint32_t)width;
        std::memcpy(r.frame + 0x88, &frame, 4);
        const Regs in = r;
        const uint32_t at = rig.Run(r);
        Kept("dash", in, r, RAX | RBP | (at == kDashBack ? R11 : 0));
        if (at == kDashBack) CHECK((uint32_t)r.r11 == (uint32_t)(frame * width), "frame %d starts at %d", frame, frame * width);
        return at;
    };
    CHECK(go(0, 64) == kDashBack && go(9, 64) == kDashBack && go(0, 640) == kDashBack && *rig.hits == 0, "frames of the strip");
    CHECK(go(10, 64) == kDashEnd && go(-1, 64) == kDashEnd && go(0, 641) == kDashEnd && go(INT32_MAX, 64) == kDashEnd && *rig.hits == 4, "frames past it");
    CHECK(go(INT32_MAX, INT32_MAX) == kDashEnd, "nothing wraps round");
    sheet[3] = 0;
    CHECK(go(0, 64) == kDashEnd && *rig.hits == 6, "no pixels");
}

static void TestBikePic() {
    Rig rig(kBikePicSite);
    BuildBikePic(rig.stub, (uintptr_t)rig.stub, rig.base, rig.Counter(), nullptr);
    rig.Exit(kBikePicLoop); rig.Exit(kBikePicDone);
    for (int32_t count : {1, 5, 20, 21, 70000}) {
        const uint32_t before = *rig.hits;
        int shown = 0;
        uint32_t at = kBikePicLoop;
        while (at == kBikePicLoop && shown < 100) {
            ++shown;
            Regs r = Fresh();
            r.r12 = 0; r.rax = (uint64_t)(uintptr_t)&count - 0x2280; r.rdi = (uint64_t)shown;
            const Regs in = r;
            at = rig.Run(r);
            Kept("bike pictures", in, r, 0);
        }
        CHECK(at == kBikePicDone && shown == (count > 20 ? 20 : count), "count %d: %d let go", count, shown);
        CHECK(*rig.hits - before == (count > 20 ? 1u : 0u), "counted once when it was cut");
    }
}

static void TestLines() {
    Rig rig(kLineSite);
    const uint64_t cell[2] = {rig.base + kLineNone + 0x100, 0};
    BuildLine(rig.stub, (uintptr_t)rig.stub, rig.base, rig.Counter(), cell);
    rig.Exit(kLineNone); rig.Exit(kLineNone + 0x100);
    uint64_t line[8] = {}, table[2] = {(uint64_t)(uintptr_t)line, 0};
    auto go = [&](uint64_t i) {
        Regs r = Fresh();
        r.rax = (uint64_t)(uintptr_t)table; r.rcx = i;
        const Regs in = r;
        const uint32_t at = rig.Run(r);
        CHECK(r.rcx == table[i], "the line itself is handed on");
        Kept("line", in, r, RCX);
        return at;
    };
    line[6] = 5;
    CHECK(go(0) == kLineNone + 0x100 && *rig.hits == 0, "loaded: on into the lookup");
    CHECK(go(1) == kLineNone && *rig.hits == 1, "empty slot");
    line[6] = 0;
    CHECK(go(0) == kLineNone && *rig.hits == 2, "a line without its data");

    Rig id(kLineIdSite);
    BuildLineId(id.stub, (uintptr_t)id.stub, id.base, id.Counter(), nullptr);
    id.Exit(kLineIdBack); id.Exit(kLineIdNone);
    line[0] = 0xAAAA00000042ull;
    for (int i = 0; i < 2; ++i) {
        Regs r = Fresh();
        r.rcx = (uint64_t)(uintptr_t)table; r.rax = (uint64_t)i;
        const Regs in = r;
        const uint32_t at = id.Run(r);
        CHECK(at == (i ? kLineIdNone : kLineIdBack) && (i || r.rcx == 0x42) && *id.hits == (uint32_t)i, "id %d", i);
        Kept("line id", in, r, RAX | RCX);
    }

    Rig c(kCentreSite);
    BuildCentre(c.stub, (uintptr_t)c.stub, c.base, c.Counter(), nullptr);
    c.Exit(kCentreBack); c.Exit(kCentreOut);
    uint64_t obj[2] = {0, 0x6666};
    for (int i = 0; i < 2; ++i) {
        Regs r = Fresh();
        r.rbx = (uint64_t)(uintptr_t)obj;
        const Regs in = r;
        const uint32_t at = c.Run(r);
        CHECK(at == (i ? kCentreOut : kCentreBack) && (uint32_t)r.rdx == 0 && r.rax == obj[1] && *c.hits == (uint32_t)i, "centre line %d", i);
        CHECK(!i || (Rel32(r.frame + 0x50) == 0 && Rel32(r.frame + 0x54) == 0), "the origin");
        CHECK(std::memcmp(in.frame, r.frame, 0x50) == 0 && std::memcmp(in.frame + 0x58, r.frame + 0x58, 0x300) == 0, "only those two");
        Kept("centre", in, r, RAX | RDX);
        obj[1] = 0;
    }
}

static const void* g_checked;
static int g_answer;
static int GAMECALL FakeCheck(const void* entry) { g_checked = entry; return g_answer; }
static void TestCache() {
    Rig rig(kCacheSite);
    const size_t n = BuildCache(rig.stub, (uintptr_t)rig.stub, rig.base, (uint64_t)(uintptr_t)&FakeCheck);
    CHECK(n <= 0x100, "fits (%zu)", n);
    rig.Exit(kCacheBack); rig.Exit(kCacheMiss);
    uint8_t rec[0x120] = {};
    uint8_t entries[kEntryStride * 3];
    const uint64_t e = (uint64_t)(uintptr_t)entries;
    std::memcpy(rec + 0x118, &e, 8);
    const int32_t three = 3, src = 0x1234, file = 0x5678;
    std::memcpy(rec + 0x110, &three, 4);
    for (int ok = 0; ok < 2; ++ok) {
        g_answer = ok;
        Regs r = Fresh();
        r.r13 = (uint64_t)(uintptr_t)rec; r.rdi = kEntryStride; r.r14 = 1;
        std::memcpy(r.frame + 0x44, &src, 4);
        std::memcpy(r.frame + 0x54, &file, 4);
        std::memset(r.frame + 0x5c, 0, 4); r.frame[0x5c] = 1;
        const Regs in = r;
        const uint32_t at = rig.Run(r);
        CHECK(g_checked == entries + kEntryStride, "the entry that was just read");
        if (ok) {
            CHECK(at == kCacheBack && (uint32_t)r.rdx == 0x1234 && (uint32_t)r.rcx == 0x5678, "whole: on as before");
            CHECK(std::memcmp(in.frame, r.frame, sizeof(r.frame)) == 0, "the stack as it was");
            Kept("cache", in, r, RAX | RCX | RDX | R8 | R9 | R10 | R11);
        } else {
            CHECK(at == kCacheMiss && r.r14 == 3 && Rel32(r.frame + 0x5c) == 3, "broken: as if it was not in the cache");
            Kept("cache", in, r, RAX | RCX | RDX | R8 | R9 | R10 | R11 | R14);
        }
    }
}
#endif

// ---- 13, 14: indexes from positions -----------------------------------------------------------------
template <class T> static void Put(uint8_t* p, size_t off, T v) { std::memcpy(p + off, &v, sizeof(v)); }

static void TestPositions() {
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    CHECK(Trunc(2.9f) == 2 && Trunc(-2.9f) == -2 && Trunc(nan) == INT32_MIN && Trunc(-inf) == INT32_MIN &&
          Trunc(3e9f) == INT32_MIN && Trunc(-2147483648.0f) == INT32_MIN && Trunc(2147483520.0f) == 2147483520, "cvttss2si");
#if defined(__SSE__) || defined(_M_X64)
    for (float f : {0.0f, 1.5f, -1.5f, 1e9f, -1e9f, 4e9f, -4e9f, nan, inf, -inf})
        CHECK(Trunc(f) == _mm_cvttss_si32(_mm_set_ss(f)), "as the processor does it (%f)", (double)f);
#endif
    uint8_t g[0x30] = {};
    Put(g, 0, 0.5f); Put(g, 0x10, 100); Put(g, 0x20, (const void*)g);
    CHECK(!GrooveOutside(g, 0, 0) && !GrooveOutside(g, 49.9f, 3) && !GrooveOutside(g, 50.0f, 3) && !GrooveOutside(g, 99.9f, 0) &&
          !GrooveOutside(g, -0.4f, 0), "on the track, and one lap on");
    CHECK(GrooveOutside(g, nan, 0) && GrooveOutside(g, 0, nan) && GrooveOutside(g, inf, 0) && GrooveOutside(g, 100.0f, 0) &&
          GrooveOutside(g, -0.5f, 0) && GrooveOutside(g, 1e30f, 0), "outside");
    Put(g, 0, 0.0f); CHECK(GrooveOutside(g, 1, 0) && GrooveOutside(g, 0, 0), "cells of no length");
    Put(g, 0, 0.5f); Put(g, 0x10, 0); CHECK(GrooveOutside(g, 0, 0), "no cells");
    Put(g, 0x10, 5); Put(g, 0x20, (const void*)nullptr); CHECK(GrooveOutside(g, 0, 0), "no data");

    uint8_t h[0x30] = {};
    Put(h, 0, 257); Put(h, 4, 129); Put(h, 0x10, (const void*)h); Put(h, 0x18, 512.0f); Put(h, 0x1c, 256.0f); Put(h, 0x24, -10.0f); Put(h, 0x2c, 20.0f);
    CHECK(!HeightOutside(h, -10, 20) && !HeightOutside(h, 502, 276) && !HeightOutside(h, 100, 100) && !HeightOutside(h, 9999, 9999), "inside, and past the end");
    CHECK(HeightOutside(h, nan, 30) && HeightOutside(h, 30, nan) && HeightOutside(h, -13, 30) && HeightOutside(h, 30, 17), "NaN, or before the start");
    Put(h, 0x18, 0.0f); CHECK(HeightOutside(h, -10, 30), "a map with no width");

    uint8_t l[0x60] = {};
    const float corner[3] = {0, 0, 0};
    Put(l, 0x18, 10); Put(l, 0x1c, 5); Put(l, 0x20, 8); Put(l, 0x48, (const void*)l);
    for (int i = 0; i < 3; ++i) { Put(l, 0x24 + 4 * i, 2.0f); Put(l, 0x50 + 4 * i, 3.0f); }
    CHECK(!LightOutside(l, corner), "in the grid");
    Put(l, 0x50, 1e6f); CHECK(!LightOutside(l, corner), "past the end: the game answers that itself");
    Put(l, 0x50, -500.0f); CHECK(LightOutside(l, corner), "before the start");
    Put(l, 0x50, nan); CHECK(LightOutside(l, corner), "NaN");

    std::vector<uint8_t> t(0x800);
    auto tp = t.data();
    Put(tp, 0x740, 1000); Put(tp, 0x744, 700); Put(tp, 0x790, 256); Put(tp, 0x794, 256); Put(tp, 0x798, 4); Put(tp, 0x79c, 3);
    for (size_t off : {0x7a8, 0x750, 0x748, 0x7b0, 0x7e8}) Put(tp, off, (const void*)tp);
    std::vector<int> seen(1000 * 700);
    for (int i = 0; i < 12; ++i) {
        const Piece p = FindPiece(tp, i);
        CHECK(p.ok && p.last < seen.size(), "piece %d", i);
        const int w = i % 4 == 3 ? 1000 - 768 : 256;
        for (uint64_t a = p.first; a + (uint64_t)w - 1 <= p.last; a += 1000) for (int x = 0; x < w; ++x) ++seen[a + (uint64_t)x];
    }
    bool once = true; for (int n : seen) once = once && n == 1;
    CHECK(once, "the twelve pieces cover the ground exactly once");
    CHECK(!FindPiece(tp, 12).ok && !FindPiece(tp, -1).ok && !FindPiece(tp, INT32_MAX).ok, "no such piece");
    Put(tp, 0x7a8, (const void*)nullptr); CHECK(!FindPiece(tp, 0).ok, "the ground is gone");
    CHECK(ImageBytes(3, 2, 4) == 24 && ImageBytes(-3, 2, 4) == 0 && ImageBytes(65536, 65536, 4) == (size_t)1 << 34, "image sizes");
}

int main() {
    TestTables();
    TestChain();
    TestPositions();
#ifdef GAMECALL
    TestSort();
    TestClock();
    TestAnimList();
    TestSound();
    TestCache();
    TestNode();
    TestPad();
    TestDash();
    TestBikePic();
    TestLines();
#endif
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("crashguards: all checks passed\n");
    return 0;
}
