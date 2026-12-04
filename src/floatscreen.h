// src/floatscreen.h: a floating screen on any bike, showing MXB App's display channel 5 (the one
// the frost_custom5 tablet shows). Where it floats is set from the F8 menu and kept in
// frostmod_radar.cfg; frostmod.cpp (PIP3D section) draws it fixed in the view (the default) or on
// the bike's own matrix.
#pragma once

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace floatscreen {

constexpr int kChannel = 5;

/// From the middle of the rider's hands (pip3d::Grips), in the rider's terms: right, up, ahead. pitch: the face tips up from facing the rider straight on (0) to the sky (90).
/// yaw: the face turns toward the rider's right (+). width in metres; the screen is 2:1 like the
/// channel.
struct Place {
    float right = 0, up = 0.17f, ahead = 0.08f;
    float pitch = 22, yaw = 0, width = 0.22f;
};

/// In the view: from the eye, in the same terms. Low in the middle of the picture, facing the eye.
constexpr Place kViewHome{0, -0.10f, 0.45f, 12, 0, 0.22f};

struct Config {
    bool on = false;
    bool bike = false;    // on the bike (`at`), else fixed in the view (`view`): leaning can't reach it
    Place at;
    Place view = kViewHome;
};
inline Place& Active(Config& c) { return c.bike ? c.at : c.view; }

/// The quick spots F8 > V walks: a rally tower above the bars, and either side of them. Each
/// faces between the rider's eyes standing and sitting (on the rig, from the hands: 0.38 m up
/// and 0.27 m back standing, 0.23 m up sitting); the tower stays ahead of the standing head. The
/// side spots stay within about 35 degrees of straight ahead, so all of the window is in a 16:9 view.
/// In the view: low in the middle, low left and low right, each facing the eye.
inline const Place* Spots(int* n, bool view) {
    static const Place k[] = {
        {0, 0.17f, 0.08f, 22, 0, 0.22f},
        {-0.17f, 0.14f, 0.10f, 25, 25, 0.16f},
        {0.17f, 0.14f, 0.10f, 25, -25, 0.16f},
    };
    static const Place v[] = {
        kViewHome,
        {-0.16f, -0.09f, 0.45f, 11, 20, 0.18f},
        {0.16f, -0.09f, 0.45f, 11, -20, 0.18f},
    };
    *n = 3;
    return view ? v : k;
}
/// FROST_VIDEO's tablet picture (frost_custom5) as model.edf stores it in the steer object, the
/// space the game draws it in: its top left, top right and bottom left corners, in metres (x right,
/// y up, z forward). Used with the mouse like the floating screen (\).
constexpr float kTabletTL[3] = {-0.1f, 0.472f, 0.0575f}, kTabletTR[3] = {0.1f, 0.472f, 0.0575f},
                kTabletBL[3] = {-0.1f, 0.3932f, -0.0041f};
constexpr float kTabletWidth = 0.200f;
/// Where the steer object hangs in the bike's model space (Y up, -Z forward): FROST_VIDEO.geom's
/// chassis_steer. The load drawn there is the steer object's matrix (2.9 cm lower on the rig).
constexpr float kTabletSteer[3] = {0, 1.013f, -0.357f};
constexpr char kTabletBike[] = "FROST_VIDEO";

inline const char* SpotName(int i, bool view) {
    static const char* k[] = {"above the bars", "left of the bars", "right of the bars"};
    static const char* v[] = {"low in the middle", "low left", "low right"};
    return i >= 0 && i < 3 ? (view ? v : k)[i] : "your own spot";
}

inline float Clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/// Kept to where a screen still belongs to the bike and faces somewhere sensible.
/// In the view: never nearer the eye than 0.2 m.
inline Place Clamped(Place p, bool view) {
    p.right = Clampf(p.right, -0.8f, 0.8f);
    p.up = Clampf(p.up, -0.6f, 0.8f);
    p.ahead = view ? Clampf(p.ahead, 0.2f, 1.5f) : Clampf(p.ahead, -1.2f, 0.8f);
    p.pitch = Clampf(p.pitch, -30, 90);
    p.yaw = Clampf(p.yaw, -90, 90);
    p.width = Clampf(p.width, 0.06f, 0.6f);
    return p;
}

/// Column-major: screen space (x right, y up across the face, z out of the face, in metres) to
/// the bike's model space, `grip` being the middle of the hands there. That space has Y up and -Z
/// forward, and X to the rider's LEFT: on the rig a screen set left of the bars drew on the right,
/// its picture mirrored.
inline void ModelMatrix(const Place& p, float gx, float gy, float gz, float* m) {
    const float a = p.pitch * 0.017453293f, b = p.yaw * 0.017453293f;
    const float ca = std::cos(a), sa = std::sin(a), cb = std::cos(b), sb = std::sin(b);
    // In the rider's terms (x right): facing the rider (+Z) tipped up by pitch, then turned about Y
    // by yaw. Mirrored into the bike's X below.
    const float n[3] = {sb * ca, sa, cb * ca};
    const float v[3] = {-sb * sa, ca, -cb * sa};
    const float u[3] = {v[1] * n[2] - v[2] * n[1], v[2] * n[0] - v[0] * n[2], v[0] * n[1] - v[1] * n[0]};
    const float r[16] = {-u[0], u[1], u[2], 0, -v[0], v[1], v[2], 0, -n[0], n[1], n[2], 0,
                         gx - p.right, gy + p.up, gz - p.ahead, 1};
    std::memcpy(m, r, sizeof(r));
}

/// The same in eye space (x right, y up, -z ahead), from the eye.
inline void ViewMatrix(const Place& p, float* m) {
    ModelMatrix(p, 0, 0, 0, m);
    for (int c = 0; c < 4; ++c) m[c * 4] = -m[c * 4];   // eye space has x to the right: no mirror
}

/// How much of the screen to draw with the eye at (x, y, z) in its own metres: none within 4 cm
/// of it, all from 12 cm, so a rider leaning into a screen on the bike never sees it cut through.
inline float NearFade(float x, float y, float z, float width) {
    const float dx = std::fmax(std::fabs(x) - width / 2, 0.0f), dy = std::fmax(std::fabs(y) - width / 4, 0.0f);
    return Clampf((std::sqrt(dx * dx + dy * dy + z * z) - 0.04f) / 0.08f, 0, 1);
}

/// Where the line of sight through a point on the game's picture (nx, ny: -1..1, y up) meets
/// the screen's plane, in the screen's own metres (x right, y up from its middle). `inv` is the
/// inverse of projection * the screen's modelview (column-major).
inline bool Plane(const float* inv, float nx, float ny, float* x, float* y) {
    float p[2][3];
    for (int k = 0; k < 2; ++k) {
        const float in[4] = {nx, ny, k ? 1.0f : -1.0f, 1};
        float o[4];
        for (int r = 0; r < 4; ++r) o[r] = inv[r] * in[0] + inv[4 + r] * in[1] + inv[8 + r] * in[2] + inv[12 + r] * in[3];
        if (!(std::fabs(o[3]) > 1e-9f)) return false;
        for (int r = 0; r < 3; ++r) p[k][r] = o[r] / o[3];
    }
    const float dz = p[0][2] - p[1][2];
    if (!(std::fabs(dz) > 1e-9f)) return false;   // looking along the face
    const float t = p[0][2] / dz;
    if (t < 0) return false;                        // the face is behind the eye
    *x = p[0][0] + (p[1][0] - p[0][0]) * t, *y = p[0][1] + (p[1][1] - p[0][1]) * t;
    return std::isfinite(*x) && std::isfinite(*y);
}

/// The picture under a point of the plane, 0..1 from its top left; false off the picture.
inline bool Uv(float x, float y, float width, float* u, float* v) {
    const float hw = width / 2, hh = width / 4;
    *u = (x + hw) / (2 * hw), *v = (hh - y) / (2 * hh);
    return *u >= 0 && *u <= 1 && *v >= 0 && *v <= 1;
}

/// Column-major: a picture's own metres (x right, y up across it, z out of it, from its middle) to
/// the space its top left, top right and bottom left corners are given in, as ModelMatrix's are.
inline void FaceMatrix(const float* tl, const float* tr, const float* bl, float* m) {
    float r[3], u[3];
    for (int k = 0; k < 3; ++k) r[k] = tr[k] - tl[k], u[k] = tl[k] - bl[k];
    const float rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]), ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    for (int k = 0; k < 3; ++k) r[k] /= rl, u[k] /= ul;
    const float n[3] = {r[1] * u[2] - r[2] * u[1], r[2] * u[0] - r[0] * u[2], r[0] * u[1] - r[1] * u[0]};
    const float c[16] = {r[0], r[1], r[2], 0, u[0], u[1], u[2], 0, n[0], n[1], n[2], 0,
                         (tr[0] + bl[0]) / 2, (tr[1] + bl[1]) / 2, (tr[2] + bl[2]) / 2, 1};
    std::memcpy(m, c, sizeof(c));
}

/// Slides the screen within its own plane by dx right, dy up (its metres), as a mouse drag does.
inline void Slide(Place& p, float dx, float dy) {
    const float a = p.pitch * 0.017453293f, b = p.yaw * 0.017453293f;
    // The face's right and up in the rider's terms (right, up, back), as ModelMatrix builds them.
    const float u[3] = {std::cos(b), 0, -std::sin(b)};
    const float v[3] = {-std::sin(b) * std::sin(a), std::cos(a), -std::cos(b) * std::sin(a)};
    p.right += dx * u[0] + dy * v[0];
    p.up += dx * u[1] + dy * v[1];
    p.ahead -= dx * u[2] + dy * v[2];
}

/// One settings line. True if it was one of ours.
inline bool ParseCfgLine(const char* line, Config& c) {
    struct K { const char* k; float* f; };
    const K keys[] = {{"screenx=", &c.at.right}, {"screeny=", &c.at.up}, {"screenz=", &c.at.ahead},
                      {"screenpitch=", &c.at.pitch}, {"screenyaw=", &c.at.yaw}, {"screenw=", &c.at.width},
                      {"viewx=", &c.view.right}, {"viewy=", &c.view.up}, {"viewz=", &c.view.ahead},
                      {"viewpitch=", &c.view.pitch}, {"viewyaw=", &c.view.yaw}, {"vieww=", &c.view.width}};
    if (std::strncmp(line, "screen=", 7) == 0) { c.on = std::atoi(line + 7) == 1; return true; }
    if (std::strncmp(line, "screenanchor=", 13) == 0) { c.bike = std::strncmp(line + 13, "bike", 4) == 0; return true; }
    for (const K& k : keys) {
        const size_t n = std::strlen(k.k);
        if (std::strncmp(line, k.k, n) != 0) continue;
        char* end = nullptr;
        const float v = std::strtof(line + n, &end);
        if (end != line + n && std::isfinite(v)) *k.f = v;
        c.at = Clamped(c.at, false), c.view = Clamped(c.view, true);
        return true;
    }
    return false;
}

/// The lines to save: only what differs from the default.
inline std::string CfgLines(const Config& c) {
    const Place d, dv = kViewHome;
    std::string s;
    char b[48];
    auto add = [&](const char* k, float v, float dv) {
        if (std::fabs(v - dv) < 1e-4f) return;
        std::snprintf(b, sizeof(b), "%s%.3f\n", k, v);
        s += b;
    };
    if (c.on) s += "screen=1\n";
    if (c.bike) s += "screenanchor=bike\n";
    add("screenx=", c.at.right, d.right);
    add("screeny=", c.at.up, d.up);
    add("screenz=", c.at.ahead, d.ahead);
    add("screenpitch=", c.at.pitch, d.pitch);
    add("screenyaw=", c.at.yaw, d.yaw);
    add("screenw=", c.at.width, d.width);
    add("viewx=", c.view.right, dv.right);
    add("viewy=", c.view.up, dv.up);
    add("viewz=", c.view.ahead, dv.ahead);
    add("viewpitch=", c.view.pitch, dv.pitch);
    add("viewyaw=", c.view.yaw, dv.yaw);
    add("vieww=", c.view.width, dv.width);
    return s;
}

}  // namespace floatscreen
