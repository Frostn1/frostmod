// barhold.h - Linen bug 3: at walking pace the handlebars fall to full lock on their own.
//
// THE BUG, as a rider sees it. Rolling at 1 to 3 m/s (a tight uphill turn, a rut entry, the
// start of a climb) with the stick centred, the bars drift to the stop within a few seconds
// and stay there whatever the stick does. With stability help off the bike then swings from
// lock to lock until it tips over.
//
// WHY. The steering function (0x19D3E0, once per physics step) turns the bars with a torque
// on the steering joint, and has two ways to choose it:
//   under 1 m/s   a PD that holds the bar angle at stick x full lock (0x19EC29, 0x19ED01)
//   from 1 m/s    a PID on lean error, with the lean target scaled by speed/6 below 6 m/s
// Between 1 and about 3 m/s the second one has nothing to act on: the bike is upright, the
// lean target is near zero, and its output stays under 0.5 N*m while the front end falls into
// the turn. The hold is switched off well below the speed where the lean controller works.
//
// WHAT THIS DOES. The game's function still runs. Afterwards we work out the torque its own
// bar-angle hold would have asked for, from the same fields and gains but aiming at
// kStickGain x stick x full lock, and add the difference to the steering joint, weighted 1
// below 2.5 m/s and fading smoothly to 0 at 3.5 m/s. Above that nothing is added and the step
// is the game's own.
//
// WHO GETS IT. It changes how the bike rides, so it is a physics fix: on only on a server
// whose profile lists it (physprofile.h), the same for every rider there, off everywhere else.
// It acts below 3.5 m/s only, and it steers nothing by itself: the bars go where the stick is.
//
// No Win32 here, so tests/barhold_test.cpp runs anywhere.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace barhold {

constexpr double kThreshold    = 3.0;     // m/s: the middle of the fade
constexpr double kFadeHalf     = 0.5;     // m/s either side of it
// Held bar angle per unit of stick, in full locks. At 1 the hold turns the bike half as fast
// as the lean controller does where it takes over; 2.2 gives the same 17 degrees of bar for
// 0.15 of stick that the lean controller settles at at 3 m/s, so the fade moves nothing.
constexpr double kStickGain    = 2.2;
constexpr double kGameHoldEnds = 1.0;     // m/s: below this the game's own hold is running
constexpr double kTorqueLimit  = 250.0;   // N*m: the game's clamp on the rider's steering torque
constexpr double kDegToRad     = 0.017453292519943295;

// ---- mxbikes.exe beta21g ----------------------------------------------------------------
constexpr uintptr_t kRvaSteer       = 0x19D3E0;   // int steer(bike*, float dt)
constexpr uintptr_t kRvaJointTorque = 0x2B3490;   // void addTorque(joint*, float, float, float)

// Bike fields. Each is pinned by the kChecks window named beside it.
constexpr size_t kSpeed        = 0x264;     // float, m/s                          (damping)
constexpr size_t kStick        = 0x2D8;     // double, steer input -1..1           (target)
constexpr size_t kLock         = 0x3710;    // double, full lock in degrees        (target)
constexpr size_t kJoint        = 0x37A8;    // the steering joint                  (apply)
constexpr size_t kHoldP        = 0x3848;    // float, the hold's gain on angle     (hold)
constexpr size_t kHoldD        = 0x384C;    // float, the hold's gain on rate      (hold)
constexpr size_t kStickFlipped = 0x3850;    // int                                 (target)
constexpr size_t kBar          = 0x3DC8;    // double, bar angle in degrees        (hold)
constexpr size_t kBarRate      = 0x3DD0;    // double, degrees per second          (damping)
constexpr size_t kDamping      = 0x4108;    // double, this step's rate damping    (damping)
constexpr size_t kGameTorque   = 0x4110;    // double, what the game just asked for (stored)
constexpr size_t kFrontOnGround = 0x132F0;  // int                                 (ground)
constexpr size_t kSteerMode    = 0x2454C;   // int                                 (apply)
constexpr int    kModeDirect   = 3;         // bars pinned to the stick by joint stops: no torque

struct Check { uintptr_t rva; size_t len; uint8_t bytes[0x56]; };
inline constexpr Check kChecks[] = {
    // target: movsd xmm8,[rsi+3710] ; mulsd xmm8,[rsi+2D8] ; cmp [rsi+3850],r14d
    {0x19ED01, 0x19, {0xF2, 0x44, 0x0F, 0x10, 0x86, 0x10, 0x37, 0x00, 0x00, 0xF2, 0x44, 0x0F, 0x59, 0x86, 0xD8, 0x02,
                      0x00, 0x00, 0x44, 0x39, 0xB6, 0x50, 0x38, 0x00, 0x00}},
    // hold: (bar - target) * [3848] + d/dt * [384C], in degrees
    {0x19EF88, 0x56, {0xF2, 0x0F, 0x10, 0x8E, 0xC8, 0x3D, 0x00, 0x00, 0x66, 0x0F, 0x6E, 0x84, 0x24, 0x38, 0x03, 0x00,
                      0x00, 0xF2, 0x0F, 0x10, 0x2D, 0x7F, 0x4A, 0x1B, 0x00, 0x66, 0x44, 0x0F, 0x6E, 0x8E, 0x4C, 0x38,
                      0x00, 0x00, 0x0F, 0x5A, 0xC0, 0xF2, 0x41, 0x0F, 0x5C, 0xC8, 0x45, 0x0F, 0x5A, 0xC9, 0x66, 0x0F,
                      0x28, 0xF1, 0xF2, 0x0F, 0x5C, 0xB6, 0xD8, 0x3D, 0x00, 0x00, 0xF2, 0x0F, 0x11, 0x8E, 0xD8, 0x3D,
                      0x00, 0x00, 0xF2, 0x0F, 0x5E, 0xF0, 0x66, 0x0F, 0x6E, 0x86, 0x48, 0x38, 0x00, 0x00, 0x0F, 0x5A,
                      0xC0, 0xF2, 0x44, 0x0F, 0x59, 0xCE}},
    // damping: -(rate * ([264] * [3AF8] + [3AF0])), stored at [4108] and added to the torque
    {0x19F54A, 0x44, {0x66, 0x0F, 0x6E, 0x8E, 0x64, 0x02, 0x00, 0x00, 0xF2, 0x0F, 0x10, 0x86, 0xD0, 0x3D, 0x00, 0x00,
                      0xF2, 0x44, 0x0F, 0x10, 0x2D, 0x55, 0x43, 0x1B, 0x00, 0x0F, 0x5A, 0xC9, 0xF2, 0x0F, 0x59, 0xC5,
                      0xF2, 0x0F, 0x59, 0x8E, 0xF8, 0x3A, 0x00, 0x00, 0xF2, 0x0F, 0x58, 0x8E, 0xF0, 0x3A, 0x00, 0x00,
                      0xF2, 0x0F, 0x59, 0xC8, 0x66, 0x0F, 0x57, 0x0D, 0x5A, 0x43, 0x1B, 0x00, 0xF2, 0x0F, 0x11, 0x8E,
                      0x08, 0x41, 0x00, 0x00}},
    // stored: movsd [rsi+4110],xmm9, after the clamp
    {0x19F82E, 9, {0xF2, 0x44, 0x0F, 0x11, 0x8E, 0x10, 0x41, 0x00, 0x00}},
    // apply: cmp [rsi+2454C],3 ; mov rcx,[rsi+37A8]
    {0x19F8AD, 14, {0x83, 0xBE, 0x4C, 0x45, 0x02, 0x00, 0x03, 0x48, 0x8B, 0x8E, 0xA8, 0x37, 0x00, 0x00}},
    // ground: cmp [rsi+132F0],r14d
    {0x19ECC9, 7, {0x44, 0x39, 0xB6, 0xF0, 0x32, 0x01, 0x00}},
};

template <class T> T Field(const uint8_t* bike, size_t at) {
    T v;
    std::memcpy(&v, bike + at, sizeof v);
    return v;
}

// How much of the hold is in: 1 up to 2.5 m/s, 0 from 3.5 m/s, a smoothstep between, so the
// torque has no step and no kink where the speed crosses either end.
inline double Weight(double speed) {
    const double x = std::clamp((kThreshold + kFadeHalf - speed) / (2 * kFadeHalf), 0.0, 1.0);
    return x * x * (3 - 2 * x);
}

// The torque to add to the steering joint after the game's steering function has run for this
// step. 0 wherever the game's own choice stands: above the fade, under 1 m/s (its own hold is
// already running), with the front wheel off the ground, and in direct steering.
inline double Correction(const uint8_t* bike) {
    const double speed = Field<float>(bike, kSpeed);
    const double w = Weight(speed);
    if (w == 0 || speed < kGameHoldEnds || !Field<int>(bike, kFrontOnGround) || Field<int>(bike, kSteerMode) == kModeDirect)
        return 0;
    const double lock = Field<double>(bike, kLock);
    const double target = std::clamp(kStickGain * lock * Field<double>(bike, kStick) * (Field<int>(bike, kStickFlipped) ? -1 : 1), -lock, lock);
    const double pd = (Field<float>(bike, kHoldP) * (Field<double>(bike, kBar) - target) +
                       Field<float>(bike, kHoldD) * Field<double>(bike, kBarRate)) * kDegToRad;
    const double hold = std::clamp(pd + Field<double>(bike, kDamping), -kTorqueLimit, kTorqueLimit);
    return w * (hold - Field<double>(bike, kGameTorque));
}

}  // namespace barhold
