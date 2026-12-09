// Wet grip (src/wetgrip.h): the grip a tyre gets on wet ground, the line and puddles, and the
// stub that puts it into the game's slip function without touching the two mu it multiplies.

#include "../src/wetgrip.h"

#include <cmath>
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

using namespace wetgrip;

static void TestGrip() {
    const Weather dry{0, 1}, wet{1, 0}, puddly{1, 1};
    CHECK(Grip(dry, 0, 0.1) == 1, "a dry track leaves the game's grip alone, puddle or not");
    CHECK(std::fabs(Grip(wet, 0, 0) - kWetSoft) < 1e-9, "untouched wet dirt: %f", Grip(wet, 0, 0));
    CHECK(Grip(wet, 9, 0) > Grip(wet, 0, 0), "wet hard ground keeps more than wet dirt");
    const double off = Grip(wet, 0, 0), line = Grip(wet, 0, kLineDepth);
    CHECK(line > off && line < 1, "the packed line gets grip back but stays below dry: %f vs %f", line, off);
    CHECK(Grip(wet, 0, 0.12) == line, "with no puddles declared a deep rut is just line: %f", Grip(wet, 0, 0.12));
    const double shallow = Grip(puddly, 0, kPuddleFrom + 0.01), deep = Grip(puddly, 0, kPuddleFrom + kPuddleFull);
    CHECK(shallow < line && deep < shallow, "deeper water, less grip: %f %f %f", line, shallow, deep);
    CHECK(Grip(puddly, 0, 1.0) >= kFloor, "a flooded hole still has the floor");
    CHECK(Declared({0.8, 1}) == "wet=0.80 puddles=1.00", "%s", Declared({0.8, 1}).c_str());
}

static void TestStub() {
    const uintptr_t base = 0x140000000, site = base + kRvaSite, stub = base - 0x10000;
    const uint64_t fn = 0x7FF612345678;
    Plan p;
    CHECK(MakePlan(site, stub, fn, &p), "a stub within reach plans");
    int32_t d;
    std::memcpy(&d, p.site + 1, 4);
    CHECK(p.site[0] == 0xE9 && site + 5 + d == stub && p.site[5] == 0x90 && p.site[6] == 0x90, "the site jumps to the stub");
    std::memcpy(&d, p.stub + p.used - 4, 4);
    CHECK(p.stub[p.used - 5] == 0xE9 && stub + p.used + d == site + kSiteLen, "the stub returns after the 7 bytes");
    CHECK(std::memcmp(p.stub + p.used - 5 - kSiteLen, kCheck, kSiteLen) == 0, "the displaced load runs before the return");
    uint64_t called;
    bool found = false;
    for (size_t i = 0; i + 10 <= p.used; i++)
        if (p.stub[i] == 0x48 && p.stub[i + 1] == 0xB8 && (std::memcpy(&called, p.stub + i + 2, 8), called == fn)) found = true;
    CHECK(found, "the stub calls fn");
    // movaps xmm3/xmm5,[rsp+..] reloads mu_y and mu_x; a reload of xmm0 would throw the result away
    int reloads[6] = {};
    for (size_t i = 0; i + 5 <= p.used; i++)
        if (p.stub[i] == 0x0F && p.stub[i + 1] == 0x28 && p.stub[i + 3] == 0x24 && (p.stub[i + 2] & 0xC7) == 0x44) reloads[(p.stub[i + 2] >> 3) & 7]++;
    CHECK(reloads[0] == 0 && reloads[3] == 1 && reloads[5] == 1, "xmm0 keeps the result, xmm3 and xmm5 come back: %d %d %d", reloads[0], reloads[3], reloads[5]);
    CHECK(!MakePlan(site, site + 0x100000000ull, fn, &p), "a stub out of rel32 reach is refused");
}

// Hawkstone's grid as the game holds it: 2049 x 2049 over 550 m from (0, 0), vscale 85. The
// second slot is the loaded one, as on a client whose own world is not the first.
static void TestDug() {
    static uint8_t mem[8 + kSlotStride * kSlots] = {};
    uint8_t* slots = mem + 8;
    uint8_t* s = slots + kSlotStride;
    std::vector<int32_t> layer(2049 * 2049);
    const double cell = 550.0 / 2048;
    const int32_t dug10cm = static_cast<int32_t>(0.10 * 65535.0 * 65536.0 / 85);
    layer[static_cast<size_t>(332 / cell + 0.5) * 2049 + static_cast<size_t>(200 / cell + 0.5)] = dug10cm;
    const int one = 1, n = 2049; const float size = 550, vs = 85, zero = 0; const int32_t* lp = layer.data();
    std::memcpy(s - 8, &one, 4);
    std::memcpy(s + kCols, &n, 4); std::memcpy(s + kRows, &n, 4);
    std::memcpy(s + kSizeX, &size, 4); std::memcpy(s + kSizeZ, &size, 4); std::memcpy(s + kVScale, &vs, 4);
    std::memcpy(s + kOriginX, &zero, 4); std::memcpy(s + kOriginZ, &zero, 4); std::memcpy(s + kLayer, &lp, 8);
    CHECK(std::fabs(Dug(slots, 200, 332) - 0.10) < 1e-4, "the dug cell under the wheel: %f", Dug(slots, 200, 332));
    CHECK(Dug(slots, 200 + 0.6f, 332) == 0, "two cells over is untouched");
    CHECK(Dug(slots, -5, 332) == 0 && Dug(slots, 200, 600) == 0, "off the grid is not dug");
}

int main() {
    TestGrip();
    TestDug();
    TestStub();
    if (g_failures) { std::printf("wetgrip: %d failed\n", g_failures); return 1; }
    std::printf("wetgrip: all passed\n");
    return 0;
}
