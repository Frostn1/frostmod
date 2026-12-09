// wetgrip.h - Tellus: a wet track is slippery. Wet ground, the drying line and puddles change
// how much grip each tyre has, where that tyre touches the ground.
//
// WHERE THE GAME DECIDES GRIP. The tyre slip function (0x1A3090, per wheel, every 2 ms physics
// step) builds two peak grip coefficients: along the tyre (mu_x) and across it (mu_y). They come
// from the tyre's record for the ground material under the wheel, scaled by load and
// temperature. At 0x1A3C65 both are multiplied by one surface factor (xmm0) and handed to the
// force model (0x1E2AD0), which turns slip into force with them. We multiply that factor by
// Grip() below. Slip curves, load sensitivity and every rider aid stay the game's own: only the
// friction the ground offers changes.
//
// THE WET STATE. The server declares it (physprofile.h carries it, so every rider on a server
// rides the same ground):
//   wet      0..1  how wet the track is
//   puddles  0..1  how much standing water the dug ground holds
// Each wheel's ground comes from the game's own deformation (the rut layer, synced online):
//   - packed line: ground the bikes have worn down up to kLineDepth dries first, so the line
//     gets grip back as riders use it;
//   - puddles: water stands where the ground is dug deeper than kPuddleFrom, and the deeper
//     the water the less grip, down to the floor of kPuddleLoss.
// Tellus renders its puddles from the same layer and the same two numbers, so what you see is
// what you ride.
//
// WHO IT AFFECTS. On a client only the local bike runs the tyre model (remote riders are
// proxies), so this changes your own tyres on your own screen. It is a physics fix: on only on
// a server whose profile lists it, the same for every rider there, off everywhere else.
//
// No Win32 here, so tests/wetgrip_test.cpp runs anywhere.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>

namespace wetgrip {

// ---- mxbikes.exe beta21g --------------------------------------------------------------------
constexpr uintptr_t kRvaSlip = 0x1A3090;   // the tyre slip function, for the AOB table
// 0x1A3C5E  mov rax,[rdi+0xBFF0]      <- replaced by a jmp to the stub (7 bytes, 5 + 2 nops)
// 0x1A3C65  mulss xmm5,xmm0           ; mu_x *= surface factor
// 0x1A3C69  mulss xmm3,xmm0           ; mu_y *= surface factor
// The two branches that skip the soft-ground factor (0x1A3C0D, 0x1A3C1C) land on 0x1A3C5E itself,
// so they run through the stub too. rdi = bike + wheel * 0xE310 + 0x6C30, r13 = bike.
constexpr uintptr_t kRvaSite = 0x1A3C5E;
constexpr size_t    kSiteLen = 7;
constexpr size_t    kCheckLen = 15;
constexpr uint8_t   kCheck[kCheckLen] = {0x48, 0x8B, 0x87, 0xF0, 0xBF, 0x00, 0x00,
                                         0xF3, 0x0F, 0x59, 0xE8, 0xF3, 0x0F, 0x59, 0xD8};

// From the wheel base the stub passes (rdi).
constexpr size_t kWheelBase = 0x6C30;    // bike + wheel * kWheelStride + this
constexpr size_t kWheelStride = 0xE310;
constexpr size_t kPoint = 0xC6D0;        // float[3], the contact point (bike + 0x13300)
constexpr size_t kMaterial = 0xC6DC;     // int, the ground material id (bike + 0x1330C)

// ---- the model ------------------------------------------------------------------------------
// Starting values, tuned on the bench (docs/TELLUS.md); a change is a new profile row.
constexpr double kWetSoft = 0.62;     // fully wet dirt, sand, mud: grip left
constexpr double kWetHard = 0.78;     // fully wet everything else (concrete, wood, grass mats)
constexpr double kLineDepth = 0.02;   // m: worn this deep, the ground is the packed line
constexpr double kLineDries = 0.6;    // share of the wet loss the full line gets back
constexpr double kPuddleFrom = 0.03;  // m: dug deeper than this, water stands
constexpr double kPuddleFull = 0.06;  // m of water for the full puddle loss
constexpr double kPuddleLoss = 0.5;   // share of the remaining grip a full puddle takes
constexpr double kFloor = 0.25;

struct Weather { double wet = 0, puddles = 0; };

// The materials the game itself treats as soft ground (its own test at 0x1A3B9B).
inline bool Soft(int material) { return material >= 0 && (material <= 3 || material == 6 || material == 8); }

inline double Smooth(double x) { x = std::clamp(x, 0.0, 1.0); return x * x * (3 - 2 * x); }

// Grip multiplier for a tyre on `material`, on ground dug `dug` metres (the rut layer, + down).
inline double Grip(const Weather& w, int material, double dug) {
    if (w.wet <= 0) return 1;
    const double line = std::clamp(dug / kLineDepth, 0.0, 1.0);
    const double wet = std::clamp(w.wet, 0.0, 1.0) * (1 - kLineDries * line);
    double g = 1 - wet * (1 - (Soft(material) ? kWetSoft : kWetHard));
    const double water = std::clamp(w.puddles, 0.0, 1.0) * std::clamp(w.wet, 0.0, 1.0) * (std::max)(0.0, dug - kPuddleFrom);
    g *= 1 - kPuddleLoss * Smooth(water / kPuddleFull);
    return (std::max)(g, kFloor);
}

// ---- the rut layer --------------------------------------------------------------------------
// Three track slots of 0x6160 from game+0x568488 (offsets.h RVA_TRACK_SLOTS), one per physics
// world. A slot's terrain grid and the game's own rut layer, synced online:
constexpr size_t kSlotStride = 0x6160, kSlots = 3;
constexpr size_t kLoaded = 0;                    // int at slot - 8: the world has a track
constexpr size_t kCols = 0x740, kRows = 0x744;   // int
constexpr size_t kSizeX = 0x758, kSizeZ = 0x75C; // float, metres the grid spans
constexpr size_t kVScale = 0x760;                // float
constexpr size_t kOriginX = 0x764, kOriginZ = 0x76C;
constexpr size_t kLayer = 0x7A8;                 // int32*, one per cell, 16.16 x vscale/65535, + = dug

template <class T> T Field(const uint8_t* p, size_t at) { T v; std::memcpy(&v, p + at, sizeof v); return v; }

// Metres the ground is dug at (x, z) on the first loaded slot with a layer; 0 off the grid.
inline double Dug(const uint8_t* slots, float x, float z) {
    for (size_t i = 0; i < kSlots; i++) {
        const uint8_t* s = slots + i * kSlotStride;
        const int cols = Field<int>(s, kCols), rows = Field<int>(s, kRows);
        const int32_t* layer = Field<const int32_t*>(s, kLayer);
        if (!Field<int>(s - 8, kLoaded) || !layer || cols < 2 || rows < 2) continue;
        const double c = (x - Field<float>(s, kOriginX)) / Field<float>(s, kSizeX) * (cols - 1);
        const double r = (z - Field<float>(s, kOriginZ)) / Field<float>(s, kSizeZ) * (rows - 1);
        if (!(c >= 0 && r >= 0 && c <= cols - 1 && r <= rows - 1)) return 0;
        const int32_t v = layer[static_cast<size_t>(r + 0.5) * cols + static_cast<size_t>(c + 0.5)];
        return v * static_cast<double>(Field<float>(s, kVScale)) / (65535.0 * 65536.0);
    }
    return 0;
}

// What a server checks the rider applied: the two numbers as FrostMod read them, fixed format,
// so a rider who parsed something else proves something else.
inline std::string Declared(const Weather& w) {
    char s[48];
    snprintf(s, sizeof s, "wet=%.2f puddles=%.2f", w.wet, w.puddles);
    return s;
}

// ---- the stub -------------------------------------------------------------------------------
// float fn(uint8_t* bike, uint8_t* wheelBase, float factor), called inline at the site. Saves
// the volatile GPRs and xmm0-5 (xmm3 and xmm5 hold mu_y and mu_x), returns the factor in xmm0,
// replays the displaced load and jumps back. The site is 16-aligned in rsp, so eight pushes and
// 0x80 keep the call aligned with its 0x20 shadow space.
constexpr size_t kStubLen = 160;
struct Plan { uint8_t stub[kStubLen]; uint8_t site[kSiteLen]; size_t used; };

inline bool Rel32(uintptr_t from, uintptr_t to, int32_t* out) {
    const int64_t d = static_cast<int64_t>(to) - static_cast<int64_t>(from);
    if (d < INT32_MIN || d > INT32_MAX) return false;
    *out = static_cast<int32_t>(d);
    return true;
}

inline bool MakePlan(uintptr_t site, uintptr_t stub, uint64_t fn, Plan* p) {
    size_t n = 0;
    auto put = [&](std::initializer_list<uint8_t> b) { for (uint8_t x : b) p->stub[n++] = x; };
    std::memset(p->stub, 0xCC, sizeof p->stub);
    put({0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0x50});   // rax rcx rdx r8-r11 rax
    put({0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00});                                 // sub rsp,0x80
    for (int i = 0; i < 6; i++) put({0x0F, 0x29, static_cast<uint8_t>(0x44 + i * 8), 0x24, static_cast<uint8_t>(0x20 + i * 0x10)});
    put({0x4C, 0x89, 0xE9});                                                         // mov rcx,r13
    put({0x48, 0x89, 0xFA});                                                         // mov rdx,rdi
    put({0x0F, 0x28, 0xD0});                                                         // movaps xmm2,xmm0
    put({0x48, 0xB8});                                                               // mov rax,fn
    std::memcpy(p->stub + n, &fn, 8); n += 8;
    put({0xFF, 0xD0});                                                               // call rax
    for (int i = 1; i < 6; i++) put({0x0F, 0x28, static_cast<uint8_t>(0x44 + i * 8), 0x24, static_cast<uint8_t>(0x20 + i * 0x10)});
    put({0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00});                                 // add rsp,0x80
    put({0x58, 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58});
    for (size_t i = 0; i < kSiteLen; i++) p->stub[n++] = kCheck[i];                  // the displaced load
    p->stub[n++] = 0xE9;
    int32_t d;
    if (!Rel32(stub + n + 4, site + kSiteLen, &d)) return false;
    std::memcpy(p->stub + n, &d, 4); n += 4;
    p->used = n;
    p->site[0] = 0xE9;
    if (!Rel32(site + 5, stub, &d)) return false;
    std::memcpy(p->site + 1, &d, 4);
    p->site[5] = p->site[6] = 0x90;
    return true;
}

}  // namespace wetgrip
