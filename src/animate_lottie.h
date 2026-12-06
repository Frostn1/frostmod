// animate_lottie: an animated paint layer drawn from a Lottie file (MXBANIM v2 `effect=lottie`).
//
// ThorVG renders the Lottie on its own threads; the render thread only takes finished frames.
// Each frame is put over the paint: out = base * (1 - mask) + lottie * mask * shade, where mask and
// shade come from the paint's mask.png (R = mask, G = shade / 1.5) so the stock creases still show.
//
// Drives follow the creator naming: a slot "@speed" (0..1 = 0..120 km/h) or "@rpm" (0..1 = idle to
// redline) in the packed Lottie is set each frame; the whole Lottie also plays 1..4x faster with speed.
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
void Advance(Player& p, double dt, double speedKmh, double rpm01);

// The newest finished frame (w*h RGBA, top row first) if there is one not taken yet, else null.
// Valid until the next Take.
const uint8_t* Take(Player& p);

}  // namespace lottie
