// dyncam.h - the dynamic first-person camera (camon=1, off by default).
//
// WHERE THE CAMERA IS. MX Bikes builds its 3D pass with fixed-function GL (coachline.h has the
// findings): glFrustum on GL_PROJECTION, a constant z flip multiplied onto it, and then one
// glLoadMatrix on GL_MODELVIEW per object, each one view * model. So the camera is baked into
// every modelview load of the world pass, and pre-multiplying each of them by one eye-space
// matrix D moves the eye for the whole scene at once: everything drawn through those loads
// (and anything the game multiplies onto them) sees the same moved camera.
//
// WHEN. Only in the world pass (a perspective frustum whose shape is not square: the
// environment cube's 90-degree faces and the HUD's ortho passes are left alone), only on the
// thread that presents frames, and only while the game's own camera is the first-person one:
// some rigid modelview load of the previous frame put its eye within kFirstPersonM of the
// bike's telemetry position. The chase cameras sit 3-5 m back, the helmet eye about 1.6 m from
// the bike's reference point, so Shift+C to a chase or TV view turns all of this off by itself
// and back to the helmet turns it on again.
//
// WHAT. The head pose added on top of the game's eye, in the eye's own axes (x right, y up,
// z forward):
//   * the player's offset (camx/camy/camz, metres), pitch (campitch) and FOV (camfov, vertical
//     degrees, 0 = the game's own; the frustum is widened or narrowed in place);
//   * look into the turn from the steering angle (camsteer) and a tilt with the bike's lean
//     (camlean), both smoothed (camsmooth);
//   * look with the right stick or the mouse while its right button is held (camlook=1/2, up
//     to camlookdeg degrees in any direction, up and down too);
//   * head motion from the bike's acceleration (braking, throttle, landings, bumps): a
//     spring-damper per axis driven by the high-passed telemetry acceleration, strength
//     cammotion;
//   * OpenTrack (camopentrack=1), from either of its outputs: "freetrack 2.0 Enhanced" (the
//     FT_SharedMem mapping, read only) or "UDP over network" (6 little-endian doubles, x y z in
//     centimetres and yaw pitch roll in degrees, from 127.0.0.1:camotport only). The game itself
//     loads a FreeTrack client and polls it, but its helmet view does not move with the pose
//     (seen on a hidden copy: a 30-degree yaw changed nothing), so the pose is applied here.
//
// No Win32 or GL here, so tests/dyncam_test.cpp runs anywhere. The hooks, the panel and the
// UDP socket are in frostmod.cpp (DYNAMIC CAMERA section).
#pragma once
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace dyncam {

constexpr float kPi           = 3.14159265358979f;
constexpr float kFirstPersonM = 2.4f;   // the eye this near the bike: the helmet view

// ---------------------------------------------------------------------------------------
// Settings (frostmod_radar.cfg; MXB App writes the same keys)

enum Look { LOOK_OFF = 0, LOOK_STICK = 1, LOOK_MOUSE = 2 };

struct Config {
    bool  on        = false;
    float x = 0, y = 0, z = 0;   // metres: right, up, forward
    float pitch     = 0;         // degrees, + looks up
    float fov       = 0;         // vertical degrees, 0 = the game's own
    float steer     = 0.5f;      // 0..1 look into the turn
    float lean      = 0.3f;      // 0..1 tilt with the bike
    int   look      = LOOK_OFF;
    float lookdeg   = 70;        // how far the look goes, degrees
    float smooth    = 0.5f;      // 0..1
    float motion    = 0.6f;      // 0..2 g-forces and bumps
    bool  opentrack = false;
    int   otport    = 4242;
    int   goggle    = 0;        // 0 off, 1 goggles, 2 visor
    bool  debug     = false;     // camdebug=1: one log line a second
    bool operator==(const Config& o) const {
        return on == o.on && x == o.x && y == o.y && z == o.z && pitch == o.pitch && fov == o.fov &&
               steer == o.steer && lean == o.lean && look == o.look && lookdeg == o.lookdeg &&
               smooth == o.smooth && motion == o.motion && opentrack == o.opentrack &&
               otport == o.otport && goggle == o.goggle && debug == o.debug;
    }
    bool operator!=(const Config& o) const { return !(*this == o); }
};

inline float Clamp(float v, float lo, float hi) {
    if (!std::isfinite(v)) return lo > 0 ? lo : (hi < 0 ? hi : 0);
    return v < lo ? lo : v > hi ? hi : v;
}

/// Every value in its range (a hand-edited file or an old app can say anything).
inline void Sanitize(Config& c) {
    c.x = Clamp(c.x, -0.5f, 0.5f);
    c.y = Clamp(c.y, -0.5f, 0.5f);
    c.z = Clamp(c.z, -0.5f, 0.5f);
    c.pitch = Clamp(c.pitch, -30, 30);
    c.fov = c.fov < 1 ? 0 : Clamp(c.fov, 40, 120);
    c.steer = Clamp(c.steer, 0, 1);
    c.lean = Clamp(c.lean, 0, 1);
    c.look = c.look < 0 || c.look > 2 ? 0 : c.look;
    c.lookdeg = Clamp(c.lookdeg, 10, 120);
    c.smooth = Clamp(c.smooth, 0, 1);
    c.motion = Clamp(c.motion, 0, 2);
    c.otport = c.otport < 1024 || c.otport > 65535 ? 4242 : c.otport;
    c.goggle = c.goggle < 0 || c.goggle > 2 ? 0 : c.goggle;
}

enum Preset { PRESET_SUBTLE = 0, PRESET_RACING = 1, PRESET_CINEMATIC = 2, PRESET_COUNT = 3, PRESET_CUSTOM = 3 };
inline const char* PresetName(int p) {
    static const char* const n[] = {"Subtle", "Racing", "Cinematic", "Custom"};
    return p >= 0 && p <= 3 ? n[p] : "Custom";
}
/// A preset sets how the view moves; where the eye sits, the FOV, the look and OpenTrack stay.
/// MXB App's presets are the same numbers (Camera section).
inline void ApplyPreset(Config& c, int p) {
    switch (p) {
    case PRESET_SUBTLE:    c.steer = 0.3f; c.lean = 0.15f; c.smooth = 0.6f;  c.motion = 0.4f; break;
    case PRESET_RACING:    c.steer = 0.6f; c.lean = 0.3f;  c.smooth = 0.35f; c.motion = 0.8f; break;
    case PRESET_CINEMATIC: c.steer = 0.9f; c.lean = 0.7f;  c.smooth = 0.8f;  c.motion = 1.4f; break;
    default: break;
    }
}
inline bool Near(float a, float b) { return std::fabs(a - b) < 0.005f; }
/// Which preset the motion values are, or PRESET_CUSTOM.
inline int PresetOf(const Config& c) {
    for (int p = 0; p < PRESET_COUNT; ++p) {
        Config t = c;
        ApplyPreset(t, p);
        if (Near(t.steer, c.steer) && Near(t.lean, c.lean) && Near(t.smooth, c.smooth) && Near(t.motion, c.motion))
            return p;
    }
    return PRESET_CUSTOM;
}

/// One line of the cfg into `c` if it is one of the camera's keys.
inline bool ParseCfgLine(const char* line, Config& c) {
    if (std::strncmp(line, "cam", 3) != 0) return false;
    float f;
    int   v;
    struct F { const char* key; float* dst; } fs[] = {
        {"camx=", &c.x}, {"camy=", &c.y}, {"camz=", &c.z}, {"campitch=", &c.pitch}, {"camfov=", &c.fov},
        {"camsteer=", &c.steer}, {"camlean=", &c.lean}, {"camlookdeg=", &c.lookdeg},
        {"camsmooth=", &c.smooth}, {"cammotion=", &c.motion},
    };
    for (const F& e : fs) {
        const size_t n = std::strlen(e.key);
        if (std::strncmp(line, e.key, n) == 0) {
            if (std::sscanf(line + n, "%f", &f) == 1 && std::isfinite(f)) *e.dst = f;
            Sanitize(c);
            return true;
        }
    }
    if (std::sscanf(line, "camon=%d", &v) == 1) c.on = v == 1;
    else if (std::sscanf(line, "camlook=%d", &v) == 1) c.look = v;
    else if (std::sscanf(line, "camopentrack=%d", &v) == 1) c.opentrack = v == 1;
    else if (std::sscanf(line, "camotport=%d", &v) == 1) c.otport = v;
    else if (std::sscanf(line, "camgoggle=%d", &v) == 1) c.goggle = v;
    else if (std::sscanf(line, "camdebug=%d", &v) == 1) c.debug = v == 1;
    else return false;
    Sanitize(c);
    return true;
}

/// The lines for the cfg: only what differs from the stock values, like the rest of the file.
inline std::string CfgLines(const Config& c) {
    const Config d;
    std::string s;
    char b[64];
    auto put = [&](const char* k, float v, float dv) {
        if (v == dv) return;
        std::snprintf(b, sizeof(b), "%s=%g\n", k, double(v));
        s += b;
    };
    if (c.on) s += "camon=1\n";
    put("camx", c.x, d.x);
    put("camy", c.y, d.y);
    put("camz", c.z, d.z);
    put("campitch", c.pitch, d.pitch);
    put("camfov", c.fov, d.fov);
    put("camsteer", c.steer, d.steer);
    put("camlean", c.lean, d.lean);
    if (c.look != d.look) { std::snprintf(b, sizeof(b), "camlook=%d\n", c.look); s += b; }
    put("camlookdeg", c.lookdeg, d.lookdeg);
    put("camsmooth", c.smooth, d.smooth);
    put("cammotion", c.motion, d.motion);
    if (c.opentrack) s += "camopentrack=1\n";
    if (c.otport != d.otport) { std::snprintf(b, sizeof(b), "camotport=%d\n", c.otport); s += b; }
    if (c.goggle != d.goggle) { std::snprintf(b, sizeof(b), "camgoggle=%d\n", c.goggle); s += b; }
    if (c.debug) s += "camdebug=1\n";
    return s;
}

// ---------------------------------------------------------------------------------------
// Telemetry (MX Bikes SPluginsBikeData_t, data version 8; petride.h reads the same struct)

constexpr int kOffPosX    = 24;    // m_fPosX/Y/Z, world metres
constexpr int kOffAccel   = 48;    // m_fAccelerationX/Y/Z: the CG's, in the chassis axes, in G
constexpr int kOffRoll    = 104;   // m_fRoll, degrees
constexpr int kOffCrashed = 136;   // m_iCrashed
constexpr int kOffSteer   = 140;   // m_fSteer, degrees, negative = right
constexpr int kMinSize    = 176;

struct Bike {
    float pos[3]   = {0, 0, 0};
    float accel[3] = {0, 0, 0};
    float roll     = 0;
    float steer    = 0;
    bool  crashed  = false;
};

inline bool ReadBike(const void* data, int size, Bike* out) {
    if (!data || size < kMinSize || !out) return false;
    const char* p = (const char*)data;
    Bike        b;
    int         cr = 0;
    std::memcpy(b.pos, p + kOffPosX, 12);
    std::memcpy(b.accel, p + kOffAccel, 12);
    std::memcpy(&b.roll, p + kOffRoll, 4);
    std::memcpy(&cr, p + kOffCrashed, 4);
    std::memcpy(&b.steer, p + kOffSteer, 4);
    for (float& v : b.accel) v = std::isfinite(v) ? Clamp(v, -20, 20) : 0;
    b.roll    = std::isfinite(b.roll) ? b.roll : 0;
    b.steer   = std::isfinite(b.steer) ? Clamp(b.steer, -90, 90) : 0;
    b.crashed = cr != 0;
    *out      = b;
    return std::isfinite(b.pos[0]) && std::isfinite(b.pos[1]) && std::isfinite(b.pos[2]);
}

// ---------------------------------------------------------------------------------------
// OpenTrack "UDP over network": 48 bytes, six doubles x y z (cm) yaw pitch roll (degrees).

struct HeadPose {
    float x = 0, y = 0, z = 0;           // metres
    float yaw = 0, pitch = 0, roll = 0;  // degrees
};

inline bool ParseOpenTrack(const void* buf, int len, HeadPose* out) {
    if (!buf || len != 48 || !out) return false;
    double d[6];
    std::memcpy(d, buf, 48);
    for (double v : d)
        if (!std::isfinite(v) || std::fabs(v) > 1000) return false;
    out->x     = Clamp(float(d[0] / 100.0), -0.5f, 0.5f);
    out->y     = Clamp(float(d[1] / 100.0), -0.5f, 0.5f);
    out->z     = Clamp(float(d[2] / 100.0), -0.5f, 0.5f);
    out->yaw   = Clamp(float(d[3]), -180, 180);
    out->pitch = Clamp(float(d[4]), -90, 90);
    out->roll  = Clamp(float(d[5]), -90, 90);
    return true;
}

/// OpenTrack's "freetrack 2.0 Enhanced" output: the FT_SharedMem mapping starts with FreeTrack's
/// data block (int DataID, CamWidth, CamHeight, then float Yaw Pitch Roll in radians and X Y Z in
/// millimetres). OpenTrack writes yaw and pitch negated against its own axes; they are turned
/// back here so both outputs give the same head pose. `id` is DataID: it only moves while the
/// tracker is running.
inline bool ParseFreeTrack(const void* mem, size_t len, HeadPose* out, int* id) {
    if (!mem || len < 36 || !out) return false;
    int   did;
    float v[6];
    std::memcpy(&did, mem, 4);
    std::memcpy(v, (const char*)mem + 12, 24);
    for (float f : v)
        if (!std::isfinite(f)) return false;
    const float r2d = 180 / kPi;
    out->yaw   = Clamp(-v[0] * r2d, -180, 180);
    out->pitch = Clamp(-v[1] * r2d, -90, 90);
    out->roll  = Clamp(v[2] * r2d, -90, 90);
    out->x     = Clamp(v[3] / 1000, -0.5f, 0.5f);
    out->y     = Clamp(v[4] / 1000, -0.5f, 0.5f);
    out->z     = Clamp(v[5] / 1000, -0.5f, 0.5f);
    if (id) *id = did;
    return true;
}

// ---------------------------------------------------------------------------------------
// The head: what is added on top of the game's eye this frame

struct Input {
    float dt = 0;            // seconds since the last frame
    bool  have_bike = false; // a telemetry sample to follow
    Bike  bike;
    float look_x = 0, look_y = 0;   // -1..1: right / up
    bool  have_ot = false;
    HeadPose ot;
};

/// Yaw + left, pitch + up, roll + counter-clockwise (the view turns right when the head tilts
/// left), all degrees; x right, y up, z forward, metres.
struct Pose {
    float yaw = 0, pitch = 0, roll = 0;
    float x = 0, y = 0, z = 0;
};

constexpr float kSpringW   = 11.0f;  // rad/s: the head's settle, about 0.6 s
constexpr float kSpringZ   = 0.55f;  // damping ratio: one small overshoot
constexpr float kHighPassS = 2.0f;   // a sustained pull fades over this (gravity, a long corner)
constexpr float kMetresPerG = 0.035f;  // at cammotion=1, settled
constexpr float kMaxDisp   = 0.12f;
constexpr float kSteerGain = 0.9f;   // degrees of look per degree of steering, at camsteer=1
constexpr float kMaxSteerLook = 30;
constexpr float kLeanGain  = 0.5f;   // extra tilt per degree of bike lean, at camlean=1

struct Rig {
    float base[3] = {0, 0, 0};    // the slow part of the acceleration (high pass)
    float disp[3] = {0, 0, 0};    // the head against the bike, chassis axes
    float vel[3]  = {0, 0, 0};
    float yaw = 0, roll = 0, lyaw = 0, lpitch = 0;   // smoothed
    bool  primed = false;

    void reset() { *this = Rig{}; }

    Pose step(const Config& c, const Input& in) {
        float dt = in.dt;
        if (!(dt > 0)) dt = 0;
        if (dt > 0.1f) dt = 0.1f;   // a hitch must not fling the spring
        const bool ride = in.have_bike && !in.bike.crashed;
        // Motion: acceleration high-passed, then a spring per axis pushed against it.
        if (ride && !primed) {
            for (int i = 0; i < 3; ++i) base[i] = in.bike.accel[i];
            primed = true;
        }
        float steps = std::ceil(dt / 0.004f);
        if (steps > 25) steps = 25;
        const float h = steps > 0 ? dt / steps : 0;
        for (int s = 0; s < int(steps); ++s) {
            for (int i = 0; i < 3; ++i) {
                float a = 0;
                if (ride) {
                    base[i] += (in.bike.accel[i] - base[i]) * (h / kHighPassS);
                    a = (in.bike.accel[i] - base[i]) * kMetresPerG * kSpringW * kSpringW;
                }
                // The head lags the bike: pushed opposite to its acceleration.
                const float f = -a - kSpringW * kSpringW * disp[i] - 2 * kSpringZ * kSpringW * vel[i];
                vel[i] += f * h;
                disp[i] += vel[i] * h;
                if (disp[i] > kMaxDisp) disp[i] = kMaxDisp, vel[i] = 0;
                if (disp[i] < -kMaxDisp) disp[i] = -kMaxDisp, vel[i] = 0;
            }
        }
        // Look into the turn and tilt with the bike, and the stick or mouse look, smoothed.
        const float tau = 0.03f + c.smooth * 0.35f;
        const float k   = dt > 0 ? 1 - std::exp(-dt / tau) : 0;
        const float ty  = ride ? Clamp(in.bike.steer * kSteerGain * c.steer, -kMaxSteerLook, kMaxSteerLook) : 0;
        const float tr  = ride ? Clamp(-in.bike.roll * kLeanGain * c.lean, -30, 30) : 0;
        yaw += (ty - yaw) * k;
        roll += (tr - roll) * k;
        const float kl = dt > 0 ? 1 - std::exp(-dt / (0.03f + c.smooth * 0.12f)) : 0;
        lyaw += (-in.look_x * c.lookdeg - lyaw) * kl;
        lpitch += (in.look_y * c.lookdeg * 0.6f - lpitch) * kl;

        Pose p;
        const float m = c.motion;
        p.yaw   = yaw + lyaw;
        p.pitch = c.pitch + lpitch + m * (-disp[2] * 50 + disp[1] * 35);
        p.roll  = roll + m * (-disp[0] * 40);
        p.x     = c.x + m * disp[0];
        p.y     = c.y + m * disp[1];
        p.z     = c.z + m * disp[2];
        if (in.have_ot) {
            p.x += in.ot.x, p.y += in.ot.y, p.z -= in.ot.z;
            p.yaw += in.ot.yaw, p.pitch += in.ot.pitch, p.roll += in.ot.roll;
        }
        return p;
    }
};

// ---------------------------------------------------------------------------------------
// The matrix (column-major, m[col*4 + row], as GL takes it)

inline void Mul(const float* a, const float* b, float* out) {
    float r[16];
    for (int c = 0; c < 4; ++c)
        for (int rr = 0; rr < 4; ++rr) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a[k * 4 + rr] * b[c * 4 + k];
            r[c * 4 + rr] = s;
        }
    std::memcpy(out, r, sizeof(r));
}

/// The eye-space matrix D for `p`: new view = D * the game's view. With `zflip` the game's
/// eye space looks down +z (its projection carries a z flip), and D is conjugated by it.
inline void EyeDelta(const Pose& p, bool zflip, float* d) {
    const float d2r = kPi / 180;
    const float cy = std::cos(p.yaw * d2r), sy = std::sin(p.yaw * d2r);
    const float cp = std::cos(p.pitch * d2r), sp = std::sin(p.pitch * d2r);
    const float cr = std::cos(p.roll * d2r), sr = std::sin(p.roll * d2r);
    // The head in the GL eye (x right, y up, looking down -z): R = Ry(yaw) Rx(pitch) Rz(roll).
    float ry[16] = {cy, 0, -sy, 0, 0, 1, 0, 0, sy, 0, cy, 0, 0, 0, 0, 1};
    float rx[16] = {1, 0, 0, 0, 0, cp, sp, 0, 0, -sp, cp, 0, 0, 0, 0, 1};
    float rz[16] = {cr, sr, 0, 0, -sr, cr, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float r[16];
    Mul(ry, rx, r);
    Mul(r, rz, r);
    const float t[3] = {p.x, p.y, -p.z};
    // D = H^-1 = [R^T | -R^T t]
    for (int i = 0; i < 16; ++i) d[i] = 0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) d[j * 4 + i] = r[i * 4 + j];
    for (int i = 0; i < 3; ++i) d[12 + i] = -(r[i * 4 + 0] * t[0] + r[i * 4 + 1] * t[1] + r[i * 4 + 2] * t[2]);
    d[15] = 1;
    if (zflip) {   // F D F, F = diag(1, 1, -1, 1): flip the sign of row 2 and column 2 (not [10])
        for (int c = 0; c < 4; ++c)
            if (c != 2) d[c * 4 + 2] = -d[c * 4 + 2];
        for (int rr = 0; rr < 4; ++rr)
            if (rr != 2) d[2 * 4 + rr] = -d[2 * 4 + rr];
    }
}

inline bool Identity(const Pose& p) {
    return p.yaw == 0 && p.pitch == 0 && p.roll == 0 && p.x == 0 && p.y == 0 && p.z == 0;
}

/// A rigid modelview load's eye, -R^T t, and how far it sits from the bike, under the two
/// relations the game's GL world has had to the telemetry world (x y -z, x y z). Large for
/// anything that is not rigid.
inline float EyeToBike(const float* m, const float* bike) {
    for (int c = 0; c < 3; ++c) {
        const float n = m[c * 4] * m[c * 4] + m[c * 4 + 1] * m[c * 4 + 1] + m[c * 4 + 2] * m[c * 4 + 2];
        if (std::fabs(n - 1) > 0.02f) return 1e9f;
    }
    if (m[3] != 0 || m[7] != 0 || m[11] != 0) return 1e9f;
    float e[3];
    for (int i = 0; i < 3; ++i) e[i] = -(m[i * 4] * m[12] + m[i * 4 + 1] * m[13] + m[i * 4 + 2] * m[14]);
    const float dx = e[0] - bike[0], dy = e[1] - bike[1];
    const float a = std::sqrt(dx * dx + dy * dy + (e[2] + bike[2]) * (e[2] + bike[2]));
    const float b = std::sqrt(dx * dx + dy * dy + (e[2] - bike[2]) * (e[2] - bike[2]));
    return a < b ? a : b;
}

/// The world pass's projection: perspective (bottom row 0 0 +-1 0) and not square (the
/// environment cube's faces are). `zflip`: the game's eye space looks down +z.
inline bool WorldProjection(const float* m, bool* zflip) {
    if (std::fabs(m[3]) > 1e-4f || std::fabs(m[7]) > 1e-4f || std::fabs(m[15]) > 1e-4f) return false;
    if (std::fabs(std::fabs(m[11]) - 1) > 1e-3f || m[0] == 0 || m[5] == 0) return false;
    const float aspect = std::fabs(m[5] / m[0]);
    if (std::fabs(aspect - 1) < 0.05f) return false;
    if (zflip) *zflip = m[11] > 0;
    return true;
}

/// glFrustum's half-height at the near plane for vertical FOV `fov`, keeping the aspect.
inline void WidenFrustum(double& l, double& r, double& b, double& t, double n, float fov) {
    if (!(fov > 0) || !(n > 0) || t == b) return;
    const double want = n * std::tan(double(fov) * 0.5 * kPi / 180);
    const double have = (t - b) * 0.5;
    const double k    = want / have;
    l *= k, r *= k, b *= k, t *= k;
}

}  // namespace dyncam
