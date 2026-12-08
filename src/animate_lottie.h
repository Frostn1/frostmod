// animate_lottie: an animated paint layer drawn from a Lottie file (MXBANIM v2 `effect=lottie`).
//
// ThorVG renders the Lottie on its own threads; the render thread only takes finished frames.
// Each frame is put over the paint: out = base * (1 - mask) + lottie * mask * shade, where mask and
// shade come from the paint's mask.png (R = mask, G = shade / 1.5) so the stock creases still show.
//
// Drives follow the creator naming: each slot below that the packed Lottie has is set every frame, 0..1:
// "@speed" 0..120 km/h, "@rpm" idle to redline, "@throttle" the rider's throttle, "@shift" over the half
// second after a gear change, "@land" over the 0.8 s after a hard landing (0 the rest of the time).
// The whole Lottie also plays 1..4x faster with speed.
#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace lottie {

struct Player;
using PlayerPtr = std::unique_ptr<Player, void (*)(Player*)>;

// base and mask: w*h RGBA (mask's R/G as above). Null if the Lottie doesn't load.
PlayerPtr Make(const std::string& json, const uint8_t* base, const uint8_t* mask, int w, int h);

// Render thread, once a game frame: asks for the next frame at this time step and telemetry. The
// worker skips ahead if it is still busy, so a slow frame never stalls the game.
struct Drives {
    double speedKmh = 0, rpm = 0, throttle = 0, shift = 0, land = 0;   // speed in km/h, the rest 0..1
};
void Advance(Player& p, double dt, const Drives& d);

// The newest finished frame (w*h RGBA, top row first) if there is one not taken yet, else null.
// Valid until the next Take.
const uint8_t* Take(Player& p);

}  // namespace lottie
