// Invariants over replayguard.h, and (on Windows) the catch run for real: a seek whose decoder
// reads past its buffer answers 1 instead of faulting, and only a fault inside the given range
// is caught.

#include "../src/replayguard.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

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

using namespace replayguard;

static int32_t Disp(const uint8_t* p) { int32_t d; std::memcpy(&d, p, 4); return d; }

static void TestSeek() {
    const uint8_t* lea = kSeekBytes + kSeekLeaAt;
    CHECK(lea[0] == 0x48 && lea[1] == 0x8d && lea[2] == 0x1d, "lea rbx, [rip+disp] at +0x0D");
    CHECK(kRvaSeek + kSeekLeaAt + 7 + Disp(lea + 3) == kRvaTable, "the lea names the slot table");
    CHECK(kSeekBytes[6] == 0xff && kSeekBytes[7] == 0xc9 && kSeekBytes[8] == 0x83 && kSeekBytes[10] == 0x09,
          "dec ecx; cmp ecx, 9: replays 1..10");
    // The three moves Rewind repeats: saved -> cursor, frame, scratch.
    CHECK(Disp(kSeekBytes + 0x2A) == (int32_t)kSaved && Disp(kSeekBytes + 0x33) == (int32_t)kCursor, "cursor <- saved");
    CHECK(Disp(kSeekBytes + 0x39) == (int32_t)kSaved + 4 && Disp(kSeekBytes + 0x3F) == (int32_t)kFrame, "frame <- saved+4");
    CHECK(Disp(kSeekBytes + 0x46) == (int32_t)kSaved + 8 && Disp(kSeekBytes + 0x4D) == (int32_t)kScratch, "scratch <- saved+8");
    const size_t call = kSeekLen - 5;
    CHECK(kSeekBytes[call] == 0xe8 && kRvaSeek + call + 5 + Disp(kSeekBytes + call + 1) == 0x12C8F0,
          "the seek ends on call 0x12C8F0, the decoder");
    CHECK(kRvaDecodeLo < 0x12C8F0 && kRvaDecodeLo <= kRvaFault && kRvaFault < kRvaSeek &&
              kRvaFault2 < kRvaSeek, "both reported faults are inside [helper, seek)");
}

static void TestCatches() {
    CHECK(Catches(0xC0000005u, 0x1500, 0x1000, 0x2000), "AV inside");
    CHECK(!Catches(0xC0000005u, 0x2000, 0x1000, 0x2000), "AV at hi: outside");
    CHECK(!Catches(0xC0000005u, 0x0FFF, 0x1000, 0x2000), "AV below lo: outside");
    CHECK(!Catches(0xC0000094u, 0x1500, 0x1000, 0x2000), "divide by zero: not ours");
}

static void TestRewind() {
    static uint8_t obj[kScratch + 8];
    std::memset(obj, 0, sizeof(obj));
    const uint8_t saved[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    std::memcpy(obj + kSaved, saved, 16);
    std::memset(obj + kCursor, 0xEE, 16);   // a cursor that ran off
    Rewind(obj);
    CHECK(std::memcmp(obj + kCursor, saved, 16) == 0, "cursor, frame, scratch back to the saved spot");
    CHECK(std::memcmp(obj + kSaved, saved, 16) == 0, "saved spot untouched");
}

#ifdef _WIN32
// A seek in the decoder's shape: walk a buffer by lengths read out of it. A length that does not
// fit walks the cursor off the end, into a no-access page.
static uint8_t* g_buf = nullptr;    // 0x1000 readable, then 0x1000 no-access
static volatile int g_steps = 0;
__declspec(noinline) static void Step() { g_steps = g_steps + 1; }
// Not a leaf (it calls Step), so it has a function table entry, as the game's decoder does.
__declspec(noinline) static int FakeSeek(int replay, int frame, int* out) {
    int cursor = 0;
    for (int i = 0; i < frame; ++i) { Step(); cursor += 2 + *(volatile uint16_t*)(g_buf + cursor); }
    *out = cursor;
    return replay - 1;
}

static void Range(void* fn, uintptr_t* lo, uintptr_t* hi) {
    DWORD64 image = 0;
    const RUNTIME_FUNCTION* rf = RtlLookupFunctionEntry((DWORD64)(uintptr_t)fn, &image, nullptr);
    *lo = rf ? (uintptr_t)(image + rf->BeginAddress) : 0;
    *hi = rf ? (uintptr_t)(image + rf->EndAddress) : 0;
}

static bool FaultsUnguarded(int frame) {
    int out = 0;
    __try { FakeSeek(1, frame, &out); return false; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
}

static bool OuterSawIt(int frame, uintptr_t lo, uintptr_t hi, uintptr_t* at) {
    int out = 0;
    __try { CallCatching(&FakeSeek, 1, frame, &out, lo, hi, at); return false; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
}

static void TestLive() {
    g_buf = (uint8_t*)VirtualAlloc(nullptr, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CHECK(g_buf != nullptr, "VirtualAlloc");
    if (!g_buf) return;
    DWORD old = 0;
    VirtualProtect(g_buf + 0x1000, 0x1000, PAGE_NOACCESS, &old);
    std::memset(g_buf, 0, 0x1000);
    g_buf[2] = 0x10; g_buf[3] = 0x00;               // record 2: 16 bytes
    g_buf[0x14] = 0x00; g_buf[0x15] = 0x10;         // record 3: 0x1000 bytes, into the no-access page
    uintptr_t lo = 0, hi = 0;
    Range((void*)&FakeSeek, &lo, &hi);
    CHECK(lo && hi > lo, "the fake seek has a function table entry");

    CHECK(FaultsUnguarded(4), "unguarded, the bad record faults");

    int out = -1;
    uintptr_t at = 0;
    CHECK(CallCatching(&FakeSeek, 3, 2, &out, lo, hi, &at) == 2 && at == 0 && out == 0x14,
          "a good seek runs as it is (out %d)", out);
    out = -1;
    CHECK(CallCatching(&FakeSeek, 3, 4, &out, lo, hi, &at) == 1, "the bad seek answers 1");
    CHECK(at >= lo && at < hi, "the fault was in the seek (%p)", (void*)at);
    CHECK(out == -1, "and never got to write its answer");

    at = 0;
    CHECK(OuterSawIt(4, hi, hi + 0x100, &at) && at == 0, "a fault outside the range is not caught");
    VirtualFree(g_buf, 0, MEM_RELEASE);
}
#endif

int main() {
    TestSeek();
    TestCatches();
    TestRewind();
#ifdef _WIN32
    TestLive();
#endif
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("replayguard: all checks passed\n");
    return 0;
}
