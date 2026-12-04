// src/pip3d.h: Pip riding on the bike in 3D. The mesh, the pose, the bike frame from the
// telemetry and where it sits. `pip3d_test dump <file>` also writes a few posed meshes as text
// (one triangle a line: 9 floats and the colour) for a look at them outside the game.
#include "../src/pip3d.h"

#include <cstdio>
#include <cstring>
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

using namespace pip3d;

static void Mesh_() {
    std::vector<Tri> t;
    for (int hat = 0; hat < petride::kHats; ++hat)
        for (int f = petride::IDLE; f <= petride::SLEEP; ++f) {
            petride::Look l; l.hat = hat;
            Pose p; p.face = (petride::Face)f; p.wing = 0.9f; p.hold = 1; p.lean = 0.4f; p.squash = 0.7f; p.hop = 1;
            BuildMesh(t, l, p);
            CHECK(t.size() > 200 && t.size() < 800, "hat %d face %d: %zu triangles, low-poly", hat, f, t.size());
            float lo = 1e9f, hi = -1e9f, wide = 0;
            for (const Tri& x : t)
                for (V3 v : {x.a, x.b, x.c}) {
                    CHECK(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z), "finite");
                    lo = std::fmin(lo, v.y), hi = std::fmax(hi, v.y), wide = std::fmax(wide, std::fabs(v.z));
                }
            CHECK(lo > -0.2f && hi < 1.6f && wide < 1.0f, "about one unit tall (%.2f..%.2f, %.2f wide)", lo, hi, wide);
        }
    // Colours follow the look.
    petride::Look blue; blue.colour = 5;
    BuildMesh(t, blue, Pose());
    int bluish = 0;
    for (const Tri& x : t) bluish += ((x.rgb & 0xff) > ((x.rgb >> 16) & 0xff) + 40);
    CHECK(bluish > 50, "a blue Pip is mostly blue (%d)", bluish);
}

static void Frame_() {
    // The rig's measurement (bike standing, heading ~32 degrees): rows of m_aafRot.
    const float rot[9] = {0.848f, 0.009f, -0.530f, 0.0f, 1.0f, 0.018f, 0.530f, -0.015f, 0.848f};
    const Frame f = BikeFrame(rot);
    // The game drew the bike with Z = (0.530, -0.018, -0.848), and -Z is forward.
    CHECK(f.fwd.x < -0.52f && f.fwd.z > 0.84f && f.up.y > 0.99f, "forward is column 2 (%.3f %.3f %.3f)", f.fwd.x, f.fwd.y, f.fwd.z);
    CHECK(std::fabs(Dot(f.fwd, f.up)) < 1e-4f && std::fabs(Len(f.right) - 1) < 1e-4f, "orthonormal");
    // ... and X = (-0.848, 0, -0.530): its right, -column 0.
    CHECK(f.right.x < -0.84f && f.right.z < -0.52f, "right is -column 0");
    BikeSample r;
    char buf[200] = {};
    CHECK(!ReadBike(buf, 50, &r), "short refused");
    float pos[3] = {1, 2, 3};
    std::memcpy(buf + kOffPos, pos, 12);
    std::memcpy(buf + kOffRot, rot, 36);
    CHECK(ReadBike(buf, 200, &r) && r.pos[1] == 2 && r.rot[4] == 1, "read");
}

static void Bike_() {
    for (int mnt = BARS; mnt < kMounts; ++mnt) {
        float m[16];
        ModelToBike((Mount)mnt, petride::MEDIUM, m);
        const Spot s = MountSpot((Mount)mnt);
        CHECK(m[14] == -s.fwd && m[13] == s.up, "%s: on the mount in the bike's space", MountName((Mount)mnt));
        // Pip's forward is the bike's -Z, its up +Y, a proper rotation (no mirror).
        CHECK(FacesBack((Mount)mnt) ? (m[2] > 0 && m[5] > 0 && m[8] < 0) : (m[2] < 0 && m[5] > 0 && m[8] > 0), "axes (faces back on the bars and the rear)");
        const float det = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[4] * (m[1] * m[10] - m[2] * m[9]) + m[8] * (m[1] * m[6] - m[2] * m[5]);
        CHECK(det > 0, "not mirrored (%.5f)", det);
        CHECK(NameInBike((Mount)mnt, petride::MEDIUM).y > s.up + HeightM(petride::MEDIUM), "name above it");
    }
    CHECK(MountSpot(BARS).up > 0.8f && MountSpot(FRONT_FENDER).up > 0.5f && MountSpot(REAR_FENDER).up > 0.7f,
          "on the bike, not the ground (the origin is at ground level)");
}

static void Axes_() {
    // Model axes in the world as the rig logged them (pip3ddebug=1), the bike's up and forward
    // from the same frame's telemetry. Through `fix` both must come out Y up, -Z forward.
    auto through = [](const V3 (&a)[3], const float* f, int c) {
        return a[0] * f[c * 4] + a[1] * f[c * 4 + 1] + a[2] * f[c * 4 + 2];
    };
    const V3 stock[3] = {{-0.848f, 0, -0.530f}, {0.010f, 1.000f, -0.016f}, {0.530f, -0.019f, -0.848f}};
    const V3 blend[3] = {{0.848f, 0, 0.530f}, {-0.529f, 0.063f, 0.846f}, {-0.033f, -0.998f, 0.053f}};
    struct { const V3 (&a)[3]; V3 up, fwd; const char* name; } cases[] = {
        {stock, {0.010f, 1.000f, -0.016f}, {-0.530f, 0.019f, 0.848f}, "stock bike"},
        {blend, {0.034f, 0.998f, -0.054f}, {-0.529f, 0.064f, 0.847f}, "FROST_TACH_TEST (Blender export)"},
    };
    for (const auto& k : cases) {
        float f[16];
        CHECK(BikeAxes(k.a, k.up, k.fwd, f), "%s: matched", k.name);
        CHECK(Dot(through(k.a, f, 1), k.up) > 0.99f && Dot(through(k.a, f, 2), k.fwd) < -0.99f, "%s: Y up, -Z forward", k.name);
        CHECK(Dot(through(k.a, f, 0), Cross(k.fwd, k.up)) > 0.99f, "%s: X right, not mirrored", k.name);
    }
    float f[16];
    const V3 scaled[3] = {{1.108f, 0, 0}, {0, 0, 1.108f}, {0, -1.108f, 0}};
    CHECK(!BikeAxes(scaled, {0, 1, 0}, {0, 0, -1}, f), "a scaled object is not the bike");
    const V3 tilted[3] = {{-0.848f, 0, -0.529f}, {-0.466f, 0.473f, 0.748f}, {0.251f, 0.881f, -0.401f}};
    CHECK(!BikeAxes(tilted, {0.010f, 1.000f, -0.016f}, {-0.530f, 0.019f, 0.848f}, f), "a part turned off the bike's axes is not the bike");
}

static void Seat_() {
    // Objects near FROST_TACH_TEST in its own space (rig, pip3ddebug=1): the rider's hands are
    // the pair mirrored at grip width; the levers beside them are narrower and off-centre.
    std::vector<V3> pts = {{0, 0.03f, 0.01f}, {0, 0.89f, -0.43f}, {-0.23f, 1.24f, -0.26f}, {-0.27f, 1.22f, -0.33f},
                           {-0.26f, 1.22f, -0.28f}, {0.28f, 1.22f, -0.28f}, {0, 1.31f, -0.29f}, {0, 0.62f, 0.02f}, {-0.34f, 0.92f, -0.58f}, {0.34f, 0.92f, -0.58f}};
    V3 g;
    CHECK(Grips(pts, &g) && std::fabs(g.y - 1.22f) < 0.01f && std::fabs(g.z + 0.28f) < 0.01f && g.x == 0,
          "grips: middle of the bars (%.2f up, %.2f fwd)", g.y, -g.z);
    float half = 0;
    CHECK(Grips(pts, &g, &half) && std::fabs(half - 0.27f) < 0.001f, "each hand %.3f m from the middle", half);
    CHECK(!Grips({{0.1f, 1.2f, -0.3f}, {-0.1f, 1.2f, -0.3f}}, &g), "too narrow for hands");
    CHECK(!Grips({{0.3f, 0.3f, -0.7f}, {-0.3f, 0.3f, -0.7f}}, &g), "the footpegs are not the bars");

    // The probe: hidden up to the pad's top, seen above it.
    std::vector<bool> s(41, true);
    for (int k = 0; k < 23; ++k) s[k] = false;
    CHECK(std::fabs(SeatUp(s, 1.02f, 0.01f) - 1.25f) < 1e-4f, "on top of the pad (%.3f)", SeatUp(s, 1.02f, 0.01f));
    s[30] = false;   // something thin above (a cable): sit above it all
    CHECK(std::fabs(SeatUp(s, 1.02f, 0.01f) - 1.33f) < 1e-4f, "above the last hidden point");
    CHECK(std::isnan(SeatUp(std::vector<bool>(41, true), 1.02f, 0.01f)), "probe missed the bars: no seat");
    std::vector<bool> top(41, false);
    CHECK(std::isnan(SeatUp(top, 1.02f, 0.01f)), "all hidden (something over the bars from here): no seat");
}

static void Place_() {
    Frame f;   // fwd +x, up +y, right +z
    const float pos[3] = {10, 1, 5};
    for (int mnt = BARS; mnt < kMounts; ++mnt) {
        float m[16];
        ModelToWorld(pos, f, (Mount)mnt, petride::MEDIUM, m);
        const Spot s = MountSpot((Mount)mnt);
        CHECK(std::fabs(m[12] - (10 + s.fwd)) < 1e-4f && std::fabs(m[13] - (1 + s.up)) < 1e-4f, "%s: feet on the mount", MountName((Mount)mnt));
        CHECK(std::fabs(m[5] - HeightM(petride::MEDIUM)) < 1e-4f, "scaled to its height");
        const V3 n = NameAnchor(pos, f, (Mount)mnt, petride::MEDIUM);
        CHECK(n.y > m[13] + HeightM(petride::MEDIUM), "name above the head");
    }
    CHECK(MountSpot(FRONT_FENDER).fwd > MountSpot(BARS).fwd && MountSpot(REAR_FENDER).fwd < 0, "front ahead of the bars, rear behind");
    CHECK(MountFromCfg(2) == FRONT_FENDER && MountFromCfg(7) == OFF && MountFromCfg(-1) == OFF, "cfg values");
    CHECK(HeightM(0) < HeightM(1) && HeightM(1) < HeightM(2), "S < M < L");
}

static void Motion_() {
    Motion mo;
    petride::Mood m;
    petride::Sample air; air.air = true; air.speed = 15;
    petride::Sample ground; ground.speed = 15;
    for (int i = 0; i < 10; ++i) { m.step(air, true, 0.1f); Pose p = mo.step(m, 0, 15, 0.1f); CHECK(p.wing > 0.05f, "flaps in the air"); }
    m.step(ground, true, 0.05f);
    Pose land = mo.step(m, 0, 15, 0.05f);
    CHECK(land.face == petride::HAPPY, "cheers the landing");
    float minsq = 1;
    for (int i = 0; i < 10; ++i) { m.step(ground, true, 0.03f); minsq = std::fmin(minsq, mo.step(m, 0, 15, 0.03f).squash); }
    CHECK(minsq < 0.85f, "squashes on landing (%.2f)", minsq);
    for (int i = 0; i < 40; ++i) { m.step(ground, true, 0.05f); mo.step(m, 0, 15, 0.05f); }
    Pose settled = mo.step(m, 0, 15, 0.05f);
    CHECK(std::fabs(settled.squash - 1) < 0.02f, "springs back");
    Pose turn;
    for (int i = 0; i < 30; ++i) { m.step(ground, true, 0.05f); turn = mo.step(m, 1.2f, 15, 0.05f); }
    CHECK(turn.lean > 0.2f && turn.hold > 0.9f, "leans in and holds on in a turn (%.2f, %.2f)", turn.lean, turn.hold);
    petride::Sample still; still.speed = 0;
    Pose sleep;
    for (int i = 0; i < 500; ++i) { m.step(still, true, 0.05f); sleep = mo.step(m, 0, 0, 0.05f); }
    CHECK(sleep.face == petride::SLEEP && sleep.nod > 0.1f, "nods off when the bike sits still");
}

static void Dump(const char* path) {
    FILE* f = std::fopen(path, "w");
    if (!f) return;
    struct Case { const char* name; int colour, hat; petride::Face face; float wing, hold, lean; };
    const Case cases[] = {{"yellow", 0, 0, petride::IDLE, 0, 0, 0},       {"blue_helmet", 5, 2, petride::IDLE, 0, 0, 0},
                          {"pink_crown_air", 6, 3, petride::WOW, 1.0f, 0, 0}, {"green_cap_turn", 7, 1, petride::IDLE, 0, 1, 0.4f},
                          {"brown_shades", 2, 4, petride::HAPPY, 0, 0, 0},  {"white_sleep", 1, 0, petride::SLEEP, 0, 0, 0}};
    std::vector<Tri> t;
    for (const Case& c : cases) {
        petride::Look l; l.colour = c.colour; l.hat = c.hat;
        Pose p; p.face = c.face; p.wing = c.wing; p.hold = c.hold; p.lean = c.lean; if (c.face == petride::SLEEP) p.nod = 0.25f;
        BuildMesh(t, l, p);
        std::fprintf(f, "# %s %zu\n", c.name, t.size());
        for (const Tri& x : t)
            std::fprintf(f, "%.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %06x\n", x.a.x, x.a.y, x.a.z, x.b.x, x.b.y, x.b.z, x.c.x, x.c.y, x.c.z, x.rgb);
    }
    std::fclose(f);
}

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "dump") == 0) { Dump(argv[2]); return 0; }
    Mesh_();
    Frame_();
    Bike_();
    Axes_();
    Seat_();
    Place_();
    Motion_();
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("pip3d: all passed\n");
    return 0;
}
