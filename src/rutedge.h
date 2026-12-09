// rutedge.h - a rut wall's edge no longer launches the bike.
//
// THE BUG. Touch the edge of a deep rut, or meet a steep step, and the front wheel is thrown up
// at 5-10 m/s in a few ms; the rear follows and the rider goes over.
//
// WHERE (beta21g). The tyre model (0x1A5AF0, once per wheel per 2 ms substep) searches the
// terrain for the tyre's contact and computes the total penetration (the ground gap,
// [wheel+0x14BD8]). The normal force is a layered spring-damper on that gap, the dampers on its
// finite difference. At a steep face the search finds the face 0.15-0.2 m deep within one or two
// substeps: the force sees all of that depth at once, the dampers read it as a 20-60 m/s
// closing speed while the hub closes at 5-8 m/s, and the force sits on its clamp (about 19.7 kN)
// while the normal flips between the two faces every substep. Measured on a headless bench
// that logs every substep; tests/rutedge_test.cpp replays those rows.
//
// WHAT THIS DOES. Penetration may only enter the force as fast as the hub's own motion along the
// contact normal explains, plus `slack` m/s. A face the search discovers deep is pushed out at
// `slack` instead of within 2 ms. Steady riding and landings pass through bit-identical: there
// the gap grows no faster than the hub moves. It is applied where every path of the force code
// joins (0x1A72B2), where xmm8 is the force about to be stored and applied along the normal.
//
// No Win32 here, so tests/rutedge_test.cpp runs anywhere.
#pragma once

namespace rutedge {

// Per wheel, across substeps.
struct Wheel {
    const void* bike = nullptr;
    float eff = 0;   // penetration (m) the force has been allowed to see
};

/// The normal force to apply instead of `fn`. `gap` is the game's ground gap this substep
/// (negative = penetrating), `n` the normal fn is applied along, `vHub` the wheel body's
/// velocity, `dt` the substep.
inline float Limit(Wheel& w, const void* bike, float fn, float gap, const float n[3], const float vHub[3],
                   float dt, float slack) {
    const float depth = -gap;
    if (w.bike != bike) { w.bike = bike; w.eff = depth; }
    const float along = vHub[0] * n[0] + vHub[1] * n[1] + vHub[2] * n[2];
    const float vClose = along < 0 ? -along : 0;
    const float allowed = w.eff + (vClose + slack) * dt;
    w.eff = depth < allowed ? depth : allowed;
    // No reset after airtime: a stale eff larger than the new depth only lets the force through.
    return depth > w.eff ? fn * (w.eff / depth) : fn;
}

}  // namespace rutedge
