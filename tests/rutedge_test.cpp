// rutedge::Limit replayed on real substeps of a full-physics 250xf (beta21g, 2 ms substeps).
// Each row: ground gap, contact normal, front/rear wheel body velocity one substep earlier, and
// the normal force the game computed.

#include "../src/rutedge.h"

#include <cstdio>
#include <initializer_list>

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

struct Row { float gap, n[3], v[3], fn; };

// Front wheel meeting a 0.4 m, 75 deg step at about 14 m/s: the gap jumps 0.16 m in two
// substeps while the hub closes at 5-8 m/s, and stock fn sits on its 19.7 kN clamp.
static const Row kWall[] = {
    {-0.0281f, {-0.00f, 1.00f, 0.07f}, {4.32f, -0.05f, -13.48f}, 1035.f},
    {-0.0276f, {-0.00f, 0.99f, 0.16f}, {4.31f, -0.01f, -13.41f}, 1207.f},
    {-0.0659f, {-0.02f, 0.93f, 0.37f}, {4.28f, 0.04f, -13.32f}, 7112.f},
    {-0.1855f, {-0.19f, 0.74f, 0.65f}, {4.18f, 0.92f, -12.64f}, 11580.f},
    {-0.2361f, {-0.39f, 0.59f, 0.71f}, {3.84f, 1.84f, -11.74f}, 18260.f},
    {-0.2492f, {-0.27f, 0.75f, 0.61f}, {2.96f, 3.01f, -11.00f}, 19688.f},
    {-0.2589f, {-0.33f, 0.68f, 0.66f}, {2.66f, 4.45f, -10.68f}, 17124.f},
    {-0.2654f, {-0.20f, 0.82f, 0.53f}, {2.30f, 5.19f, -10.47f}, 19688.f},
    {-0.2700f, {-0.29f, 0.73f, 0.62f}, {2.14f, 6.63f, -10.19f}, 18889.f},
    {-0.2705f, {-0.12f, 0.89f, 0.44f}, {1.83f, 7.49f, -9.56f}, 19688.f},
    {-0.2704f, {-0.28f, 0.73f, 0.62f}, {1.99f, 9.02f, -9.40f}, 18959.f},
    {-0.2622f, {-0.05f, 0.95f, 0.32f}, {1.70f, 9.84f, -8.81f}, 19688.f},
    {-0.2505f, {-0.30f, 0.71f, 0.64f}, {1.93f, 11.10f, -8.58f}, 18257.f},
};

// Rear wheel landing after airtime, falling at 2.6 m/s: the gap grows no faster than the hub.
static const Row kLanding[] = {
    {0.00000f, {0, 1, 0}, {2.706f, -2.612f, -8.588f}, 0.0f},
    {-0.00003f, {0, 1, 0}, {2.715f, -2.654f, -8.616f}, 57.7f},
    {-0.00054f, {0, 1, 0}, {2.723f, -2.716f, -8.640f}, 2809.2f},
    {-0.00097f, {0, 1, 0}, {2.715f, -2.370f, -8.622f}, 3284.7f},
    {-0.00139f, {0, 1, 0}, {2.765f, -2.223f, -8.636f}, 3851.4f},
    {-0.00173f, {0, 1, 0}, {2.733f, -1.901f, -8.610f}, 3727.1f},
    {-0.00205f, {0, 1, 0}, {2.767f, -1.710f, -8.625f}, 3804.6f},
    {-0.00232f, {0, 1, 0}, {2.757f, -1.463f, -8.610f}, 3551.4f},
    {-0.00256f, {0, 1, 0}, {2.778f, -1.306f, -8.621f}, 3477.0f},
};

constexpr float kDt = 0.002f;
static const int kBike = 0;

int main() {
    {
        rutedge::Wheel w;
        float peak = 0;
        for (const Row& r : kWall) {
            const float fn = rutedge::Limit(w, &kBike, r.fn, r.gap, r.n, r.v, kDt, 1.0f);
            CHECK(fn <= r.fn, "the limit raised fn: %.0f over %.0f", fn, r.fn);
            if (fn > peak) peak = fn;
        }
        CHECK(peak < 11000.f, "wall hit still peaks at %.0f N (stock 19688)", peak);
        CHECK(rutedge::Limit(w, &kBike, 1207.f, -0.0276f, kWall[1].n, kWall[1].v, kDt, 1.0f) == 1207.f,
              "a shallower contact than the wall is still limited");
    }
    {
        // A landing onto a wheel whose state is stale from before the jump, and onto a fresh one.
        for (float stale : {0.0f, 0.03f}) {
            rutedge::Wheel w;
            w.bike = &kBike;
            w.eff = stale;
            for (const Row& r : kLanding) {
                const float fn = rutedge::Limit(w, &kBike, r.fn, r.gap, r.n, r.v, kDt, 1.0f);
                CHECK(fn == r.fn, "landing changed: %.1f -> %.1f (stale eff %.2f)", r.fn, fn, stale);
            }
        }
    }
    {
        // Riding on a resting tyre squash: a new bike starts from its own depth, not from 0.
        rutedge::Wheel w;
        const float n[3] = {0, 1, 0}, v[3] = {0, 0, -8};
        for (int i = 0; i < 3; ++i)
            CHECK(rutedge::Limit(w, &kBike, 900.f, -0.028f, n, v, kDt, 1.0f) == 900.f, "resting wheel limited");
    }
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("rutedge: ok\n");
    return 0;
}
