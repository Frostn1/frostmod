// src/dyncam.h: the camera's settings, presets, telemetry read, OpenTrack packet and the eye
// matrix. Pure, so CI runs it.

#include "../src/dyncam.h"

#include <cmath>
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

using namespace dyncam;

static bool Close(float a, float b, float e = 1e-4f) { return std::fabs(a - b) < e; }

static void Cfg_() {
    Config d;
    CHECK(CfgLines(d).empty(), "stock writes nothing");
    Config c;
    c.on = true; c.z = 0.05f; c.pitch = -4; c.fov = 75; c.look = LOOK_STICK; c.opentrack = true; c.otport = 5555; c.goggle = 2;
    ApplyPreset(c, PRESET_CINEMATIC);
    const std::string s = CfgLines(c);
    Config r;
    size_t a = 0;
    while (a < s.size()) {
        size_t b = s.find('\n', a);
        const std::string line = s.substr(a, b - a + 1);
        CHECK(ParseCfgLine(line.c_str(), r), "own line parses: %s", line.c_str());
        a = b + 1;
    }
    CHECK(r == c, "round trip");
    CHECK(PresetOf(r) == PRESET_CINEMATIC, "preset recognised");
    r.steer = 0.31f;
    CHECK(PresetOf(r) == PRESET_CUSTOM, "moved slider is custom");
    Config x;
    CHECK(ParseCfgLine("camx=9\n", x) && x.x == 0.5f, "clamped");
    CHECK(ParseCfgLine("camfov=20\n", x) && x.fov == 40, "fov floor");
    CHECK(ParseCfgLine("camfov=0\n", x) && x.fov == 0, "fov off");
    CHECK(ParseCfgLine("camlook=7\n", x) && x.look == 0, "bad look off");
    CHECK(ParseCfgLine("camgoggle=1\n", x) && x.goggle == 1, "goggle parses");
    CHECK(ParseCfgLine("camgoggle=9\n", x) && x.goggle == 0, "bad goggle off");
    CHECK(ParseCfgLine("camsteer=nan\n", x) && std::isfinite(x.steer), "nan ignored");
    CHECK(!ParseCfgLine("camera=1\n", x), "not a key");
    CHECK(!ParseCfgLine("pet=1\n", x), "other keys pass");
}

static void OpenTrack_() {
    double d[6] = {1, 2, 3, 10, -5, 2};
    HeadPose p;
    CHECK(ParseOpenTrack(d, 48, &p), "48 bytes parse");
    CHECK(Close(p.x, 0.01f) && Close(p.z, 0.03f) && Close(p.yaw, 10) && Close(p.pitch, -5), "cm to m, degrees");
    CHECK(!ParseOpenTrack(d, 47, &p), "short refused");
    d[3] = NAN;
    CHECK(!ParseOpenTrack(d, 48, &p), "nan refused");
    // FreeTrack: radians and millimetres, yaw and pitch negated by OpenTrack.
    struct { int id, w, h; float yaw, pitch, roll, x, y, z; } ft = {7, 0, 0, -0.5236f, 0.1745f, 0.0873f, 10, -20, 30};
    int id = 0;
    CHECK(ParseFreeTrack(&ft, sizeof(ft), &p, &id) && id == 7, "freetrack parses");
    CHECK(Close(p.yaw, 30, 0.05f) && Close(p.pitch, -10, 0.05f) && Close(p.roll, 5, 0.05f), "freetrack angles: %f %f %f", p.yaw, p.pitch, p.roll);
    CHECK(Close(p.x, 0.01f) && Close(p.y, -0.02f) && Close(p.z, 0.03f), "freetrack mm to m");
    CHECK(!ParseFreeTrack(&ft, 20, &p, &id), "short refused");
}

static void Bike_() {
    char buf[200] = {};
    float pos[3] = {10, 2, -30}, acc[3] = {0.1f, 1.0f, -0.8f}, roll = 12, steer = -8;
    std::memcpy(buf + kOffPosX, pos, 12);
    std::memcpy(buf + kOffAccel, acc, 12);
    std::memcpy(buf + kOffRoll, &roll, 4);
    std::memcpy(buf + kOffSteer, &steer, 4);
    Bike b;
    CHECK(ReadBike(buf, 176, &b), "reads");
    CHECK(b.pos[2] == -30 && b.accel[2] == -0.8f && b.roll == 12 && b.steer == -8, "fields");
    CHECK(!ReadBike(buf, 100, &b), "short refused");
}

static void Apply(const float* d, const float* p, float* o) {
    for (int r = 0; r < 3; ++r) o[r] = d[r] * p[0] + d[4 + r] * p[1] + d[8 + r] * p[2] + d[12 + r];
}

static void Matrix_() {
    float d[16];
    Pose p;
    EyeDelta(p, false, d);
    for (int i = 0; i < 16; ++i) CHECK(Close(d[i], (i % 5) == 0 ? 1.0f : 0.0f), "identity at %d", i);
    // The eye moves forward 10 cm: a point 1 m ahead (-z) is now 0.9 m ahead.
    p.z = 0.1f;
    EyeDelta(p, false, d);
    float a[3] = {0, 0, -1}, o[3];
    Apply(d, a, o);
    CHECK(Close(o[2], -0.9f), "forward: %f", o[2]);
    // The same with the game's flipped eye (looking down +z).
    EyeDelta(p, true, d);
    float af[3] = {0, 0, 1};
    Apply(d, af, o);
    CHECK(Close(o[2], 0.9f), "forward, flipped: %f", o[2]);
    // Looking left 90 degrees: a point ahead is now on the right.
    p = Pose{};
    p.yaw = 90;
    EyeDelta(p, false, d);
    Apply(d, a, o);
    CHECK(Close(o[0], 1, 1e-3f) && Close(o[2], 0, 1e-3f), "yaw left: %f %f", o[0], o[2]);
    EyeDelta(p, true, d);
    Apply(d, af, o);
    CHECK(Close(o[0], 1, 1e-3f) && Close(o[2], 0, 1e-3f), "yaw left, flipped: %f %f", o[0], o[2]);
    // Looking up: a point ahead drops below.
    p = Pose{};
    p.pitch = 30;
    EyeDelta(p, false, d);
    Apply(d, a, o);
    CHECK(o[1] < -0.4f, "pitch up: %f", o[1]);
}

static void Eye_() {
    // A view whose eye sits at (1, 2, 3) GL: identity rotation, t = -eye.
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -1, -2, -3, 1};
    float bike[3] = {1, 0.5f, -3};   // GL z = -telemetry z
    CHECK(Close(EyeToBike(m, bike), 1.5f), "eye to bike, x y -z");
    float scaled[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1};
    CHECK(EyeToBike(scaled, bike) > 1e8f, "scaled is no view");
    float proj[16] = {1.2f, 0, 0, 0, 0, 2.1f, 0, 0, 0, 0, -1, -1, 0, 0, -0.04f, 0};
    bool flip = true;
    CHECK(WorldProjection(proj, &flip) && !flip, "world projection");
    float cube[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, -1, 0, 0, -0.04f, 0};
    CHECK(!WorldProjection(cube, &flip), "square cube face is not");
    double l = -0.018, r = 0.018, b = -0.010, t = 0.010;
    WidenFrustum(l, r, b, t, 0.023, 90);
    CHECK(std::fabs(t - 0.023) < 1e-6 && std::fabs(r - 0.0414) < 1e-4, "fov 90: %f %f", t, r);
}

static void Rig_() {
    Config c;
    c.motion = 1;
    Rig rig;
    Input in;
    in.dt = 1 / 60.0f;
    in.have_bike = true;
    Pose p;
    for (int i = 0; i < 120; ++i) p = rig.step(c, in);   // settle at rest
    CHECK(Close(p.z, 0, 1e-3f) && Close(p.pitch, 0, 0.05f), "rest is still");
    in.bike.accel[2] = -1.2f;                            // braking
    float maxz = 0;
    for (int i = 0; i < 20; ++i) { p = rig.step(c, in); if (p.z > maxz) maxz = p.z; }
    CHECK(maxz > 0.02f, "braking moves the head forward: %f", maxz);
    CHECK(p.pitch < 0, "and pitches it down: %f", p.pitch);
    in.bike.accel[2] = 0;
    in.bike.steer = -10;                                  // steering right
    for (int i = 0; i < 120; ++i) p = rig.step(c, in);
    CHECK(p.yaw < -3, "looks right into a right turn: %f", p.yaw);
    in.dt = 5;                                            // a hitch
    p = rig.step(c, in);
    CHECK(std::isfinite(p.z) && std::fabs(p.z) <= kMaxDisp * 2 + 0.01f, "hitch stays bounded");
}

int main() {
    Cfg_();
    OpenTrack_();
    Bike_();
    Matrix_();
    Eye_();
    Rig_();
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("dyncam: all passed\n");
    return 0;
}
