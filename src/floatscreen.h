// src/floatscreen.h: a floating screen on any bike, showing MXB App's display channel 5 (the one
// the frost_custom5 tablet shows). Where it floats is set from the F8 menu and kept in
// frostmod_radar.cfg; frostmod.cpp (PIP3D section) draws it on the bike's own matrix.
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

struct Config {
    bool on = false;
    Place at;
};

/// The quick spots F8 > V walks: a rally tower above the bars, and either side of them. Each
/// faces between the rider's eyes standing and sitting (on the rig, from the hands: 0.38 m up
/// and 0.27 m back standing, 0.23 m up sitting); the tower stays ahead of the standing head. The
/// side spots stay within about 35 degrees of straight ahead, so all of the window is in a 16:9 view.
inline const Place* Spots(int* n) {
    static const Place k[] = {
        {0, 0.17f, 0.08f, 22, 0, 0.22f},
        {-0.17f, 0.14f, 0.10f, 25, 25, 0.16f},
        {0.17f, 0.14f, 0.10f, 25, -25, 0.16f},
    };
    *n = (int)(sizeof(k) / sizeof(k[0]));
    return k;
}
inline const char* SpotName(int i) {
    static const char* k[] = {"above the bars", "left of the bars", "right of the bars"};
    return i >= 0 && i < 3 ? k[i] : "your own spot";
}

inline float Clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/// Kept to where a screen still belongs to the bike and faces somewhere sensible.
inline Place Clamped(Place p) {
    p.right = Clampf(p.right, -0.8f, 0.8f);
    p.up = Clampf(p.up, -0.6f, 0.8f);
    p.ahead = Clampf(p.ahead, -1.2f, 0.8f);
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

/// One settings line. True if it was one of ours.
inline bool ParseCfgLine(const char* line, Config& c) {
    struct K { const char* k; float* f; };
    const K keys[] = {{"screenx=", &c.at.right}, {"screeny=", &c.at.up}, {"screenz=", &c.at.ahead},
                      {"screenpitch=", &c.at.pitch}, {"screenyaw=", &c.at.yaw}, {"screenw=", &c.at.width}};
    if (std::strncmp(line, "screen=", 7) == 0) { c.on = std::atoi(line + 7) == 1; return true; }
    for (const K& k : keys) {
        const size_t n = std::strlen(k.k);
        if (std::strncmp(line, k.k, n) != 0) continue;
        char* end = nullptr;
        const float v = std::strtof(line + n, &end);
        if (end != line + n && std::isfinite(v)) *k.f = v;
        c.at = Clamped(c.at);
        return true;
    }
    return false;
}

/// The lines to save: only what differs from the default.
inline std::string CfgLines(const Config& c) {
    const Place d;
    std::string s;
    char b[48];
    auto add = [&](const char* k, float v, float dv) {
        if (std::fabs(v - dv) < 1e-4f) return;
        std::snprintf(b, sizeof(b), "%s%.3f\n", k, v);
        s += b;
    };
    if (c.on) s += "screen=1\n";
    add("screenx=", c.at.right, d.right);
    add("screeny=", c.at.up, d.up);
    add("screenz=", c.at.ahead, d.ahead);
    add("screenpitch=", c.at.pitch, d.pitch);
    add("screenyaw=", c.at.yaw, d.yaw);
    add("screenw=", c.at.width, d.width);
    return s;
}

}  // namespace floatscreen
