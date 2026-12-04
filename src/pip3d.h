// pip3d.h - Pip riding on the bike itself: a small low-poly 3D chicken on the bars, the front
// fender or the rear fender of the rider's own bike, drawn into the game's 3D view at swap time.
//
// Pure maths and a mesh, no Win32 and no GL, so tests/pip3d_test.cpp runs it. frostmod.cpp finds
// the game's camera (the same way MXB Coach does, coachline.h ModelviewOffer + AxesLock), turns
// the bike's telemetry into a model matrix here, and draws the triangles with legacy GL.
//
// The look is MXB App's (petride::Look: colour, hat, size, name). The reactions are the 2D Pip's
// (petride::Mood: hops when riding, wow / scared in the air, cheers a landing, asleep when the
// bike sits still) plus what a 3D chicken can do: it squashes on a landing, flaps in the air and
// leans into a turn holding on with its wings.
//
// Model space: x forward (the beak), y up, z to the chicken's right; one unit is Pip's height,
// feet at y = 0. About 500 triangles with every part on.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "petride.h"

namespace pip3d {

struct V3 {
    float x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 Cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float Len(V3 a) { return std::sqrt(Dot(a, a)); }
inline V3 Norm(V3 a) {
    const float l = Len(a);
    return l > 1e-9f ? a * (1.0f / l) : V3{0, 1, 0};
}

/// One flat-shaded triangle: model-space corners and its lit colour (0xRRGGBB).
struct Tri {
    V3 a, b, c;
    uint32_t rgb = 0;
};

// ---------------------------------------------------------------------------------------
// Where it rides

enum Mount { OFF = 0, BARS = 1, FRONT_FENDER = 2, REAR_FENDER = 3, kMounts = 4 };

inline Mount MountFromCfg(int v) { return v >= 0 && v < kMounts ? Mount(v) : OFF; }

inline const char* MountName(Mount m) {
    switch (m) {
        case BARS:         return "on the bars";
        case FRONT_FENDER: return "on the front fender";
        case REAR_FENDER:  return "on the rear fender";
        default:           return "off";
    }
}

/// Where Pip's feet go in the bike's own frame, metres from the bike's origin: forward, up,
/// right. The origin is on the ground under the bike (the telemetry position's height on flat
/// ground is ~0); measured in the rig on the stock 250 (pip3ddebug=1: the front wheel is drawn
/// 0.74 m ahead of it at axle height 0.39).
struct Spot {
    float fwd, up, right;
};
inline Spot MountSpot(Mount m) {
    switch (m) {
        case BARS:         return {0.40f, 1.00f, 0.0f};
        case FRONT_FENDER: return {0.80f, 0.80f, 0.0f};
        case REAR_FENDER:  return {-0.84f, 0.93f, 0.0f};
        default:           return {0, 0, 0};
    }
}

/// Pip's height in metres for the app's S / M / L.
inline float HeightM(int size) { return size == petride::SMALL ? 0.12f : size == petride::LARGE ? 0.22f : 0.16f; }

// ---------------------------------------------------------------------------------------
// The bike's frame from the telemetry

/// MX Bikes telemetry (SPluginsBikeData_t, data version 8): position and rotation matrix.
constexpr int kOffPos = 24;   // m_fPosX, Y, Z (Y up)
constexpr int kOffVel = 36;   // m_fVelocityX, Y, Z
constexpr int kOffRot = 60;   // m_aafRot[3][3]
constexpr int kMinSize = kOffRot + 36;

struct BikeSample {
    bool  ok = false;
    float pos[3] = {0, 0, 0};
    float vel[3] = {0, 0, 0};
    float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
};

inline bool ReadBike(const void* data, int size, BikeSample* out) {
    if (!data || size < kMinSize || !out) return false;
    const char* p = (const char*)data;
    std::memcpy(out->pos, p + kOffPos, 12);
    std::memcpy(out->vel, p + kOffVel, 12);
    std::memcpy(out->rot, p + kOffRot, 36);
    for (float f : out->pos) if (!std::isfinite(f)) return false;
    for (float f : out->rot) if (!std::isfinite(f)) return false;
    out->ok = true;
    return true;
}

/// The bike's forward, up and right in the telemetry world (orthonormal, right = fwd x up).
struct Frame {
    V3 fwd{1, 0, 0}, up{0, 1, 0}, right{0, 0, 1};
};

/// The bike's frame from the telemetry rotation matrix. Measured in the rig (pip3ddebug=1): the
/// game draws the bike with the model axes X = -column 0, Y = column 1, Z = -column 2 of m_aafRot,
/// and -Z is forward (a Pip placed on +Z sat on the seat facing the chase camera). So forward is
/// column 2, up column 1, and right (forward x up) -column 0.
inline Frame BikeFrame(const float* rot) {
    Frame f;
    f.fwd   = Norm(V3{rot[2], rot[5], rot[8]});
    f.up    = Norm(V3{rot[1], rot[4], rot[7]});
    f.up    = Norm(f.up - f.fwd * Dot(f.up, f.fwd));
    f.right = Norm(Cross(f.fwd, f.up));
    return f;
}

/// On the bars Pip faces the rider, on the rear fender the chase camera; on the front fender the
/// way the bike goes.
inline bool FacesBack(Mount m) { return m == BARS || m == REAR_FENDER; }

/// Pip's model space in the bike mesh's own model space (the matrix the game draws the bike
/// with: X to the bike's right, Y up, -Z forward), column-major: on `mount`, `size` S/M/L.
inline void ModelToBike(Mount mount, int size, float* m) {
    const Spot  s = MountSpot(mount);
    const float k = HeightM(size);
    // Pip x (forward) -> bike -Z, y (up) -> +Y, z (right) -> +X; turned round to face the rider
    // on the bars and the chase camera on the rear fender, so its face is what you see.
    const float t = FacesBack(mount) ? -k : k;
    const float r[16] = {0, 0, -t, 0, 0, k, 0, 0, t, 0, 0, 0, s.right, s.up, -s.fwd, 1};
    std::memcpy(m, r, sizeof(r));
}

/// A bike exported from Blender is drawn with other model axes than a stock one (FROST_TACH_TEST:
/// Z down, Y forward), so its own matrix failed the Y-up/-Z-forward match and Pip fell back to the
/// telemetry, which trails the drawn bike. Given a candidate's model axes in the world, `fix` is
/// the axis swap (column-major) that brings them to X right, Y up, -Z forward; false unless the
/// axes are unscaled and one lies along up and another along forward (within 18 degrees: the
/// rider's parts lean 25 degrees and more, the bike's own matrix is the telemetry's).
inline bool BikeAxes(const V3 (&axis)[3], V3 up, V3 fwd, float* fix) {
    int u = -1, f = -1;
    float su = 0, sf = 0;
    for (int i = 0; i < 3; ++i) {
        const float len = Len(axis[i]);
        if (!(len > 0.9f && len < 1.1f)) return false;
        const float du = Dot(axis[i], up) / len, df = Dot(axis[i], fwd) / len;
        if (std::fabs(du) >= 0.95f) u = i, su = du > 0 ? 1.0f : -1.0f;
        if (std::fabs(df) >= 0.95f) f = i, sf = df > 0 ? 1.0f : -1.0f;
    }
    if (u < 0 || f < 0 || u == f) return false;
    const V3 e[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const V3 y = e[u] * su, z = e[f] * -sf, x = Cross(y, z);
    const float r[16] = {x.x, x.y, x.z, 0, y.x, y.y, y.z, 0, z.x, z.y, z.z, 0, 0, 0, 0, 1};
    std::memcpy(fix, r, sizeof(r));
    return true;
}

/// How far in front of the rider's hands Pip sits on the bars. Between the hands the rider's
/// helmet comes down onto Pip when he leans over the bars; the stock 250's clamp, where Pip sat
/// from the start, is this far ahead of its grips (0.40 m against 0.275 m).
constexpr float kBarsAhead = 0.125f;

/// The rider's hands among the objects drawn near the bike, in the bike's model space (X right,
/// Y up, -Z forward): the two that mirror each other across the bike at grip width. They hold
/// the bars on every bike, so their middle is the middle of the bars, whatever the bike's
/// shape (the stock bars spot sat inside FROST_TACH_TEST's crossbar pad). Other pairs mirror too
/// (hand guards, shrouds: 0.92 m up on FROST_TACH_TEST), lower down: the highest pair wins.
/// `half`: how far each hand is from the middle.
inline bool Grips(const std::vector<V3>& pts, V3* mid, float* half = nullptr) {
    float top = -1;
    for (size_t i = 0; i < pts.size(); ++i)
        for (size_t j = i + 1; j < pts.size(); ++j) {
            const V3 a = pts[i], b = pts[j];
            const float w = std::fabs(a.x - b.x);
            if (!(w > 0.3f && w < 0.9f) || std::fabs(a.x + b.x) > 0.04f) continue;
            if (std::fabs(a.y - b.y) > 0.03f || std::fabs(a.z - b.z) > 0.03f) continue;
            if (!(a.y > 0.7f && a.y < 1.6f && -a.z > -0.1f && -a.z < 0.8f) || a.y <= top) continue;
            top = a.y, *mid = V3{0, (a.y + b.y) / 2, (a.z + b.z) / 2};
            if (half) *half = w / 2;
        }
    return top > 0;
}

/// The top of whatever is on the bars, from a probe up the bars' middle: `seen[k]` says whether
/// the point `lo + k * step` up was in front of the depth buffer. The seat is the lowest point
/// from which every point above is seen; NAN when the top one is hidden too (something over the
/// bars from this view) or the bottom one is seen (the probe missed the bars): ask again later.
inline float SeatUp(const std::vector<bool>& seen, float lo, float step) {
    if (seen.empty() || !seen.back() || seen.front()) return NAN;
    size_t k = seen.size() - 1;
    while (k > 0 && seen[k - 1]) --k;
    return lo + step * (float)k;
}

/// The name's anchor in the bike mesh's model space: just above Pip's head.
inline V3 NameInBike(Mount mount, int size) {
    const Spot s = MountSpot(mount);
    return V3{s.right, s.up + HeightM(size) * 1.35f, -s.fwd};
}

// ---------------------------------------------------------------------------------------
// The pose: what Pip is doing this frame

struct Pose {
    petride::Face face = petride::IDLE;
    float hop    = 0;   // 0..1, up off its feet
    float squash = 1;   // y scale (landing), x/z get 1/sqrt
    float wing   = 0;   // wing lift, radians (flap in the air)
    float hold   = 0;   // 0..1: wings forward, holding on (turns)
    float lean   = 0;   // radians, about its forward axis, into a turn
    float shake  = 0;   // -1..1 sideways (crash)
    float nod    = 0;   // radians, head forward (asleep)
};

/// The 3D extras over petride::Mood, stepped once a drawn frame.
class Motion {
public:
    void reset() { *this = Motion(); }
    /// `m` the 2D mood (stepped already), `turn_rate` the heading's change in rad/s (+ right),
    /// `speed` m/s, `dt` seconds.
    Pose step(const petride::Mood& m, float turn_rate, float speed, float dt) {
        if (!(dt > 0.0f) || dt > 0.5f) dt = 0.0f;
        t_ += dt;
        Pose p;
        p.face  = m.face;
        p.hop   = m.hop;
        p.shake = m.shake;
        // A landing: the cheer starts (HAPPY after air). Squash, then spring back.
        const bool air = m.air_for > 0.0f;
        if (was_air_ && !air && m.face == petride::HAPPY) squash_ = 1.0f;
        was_air_ = air;
        p.squash = 1.0f - 0.35f * squash_;              // flat on the landing, back in a third of a second
        squash_ = std::fmax(0.0f, squash_ - dt * 3.0f);
        // Wings: flap in the air, a slow breath otherwise; held forward through a turn.
        if (air) p.wing = 0.55f + 0.45f * std::sin(t_ * 22.0f);
        else     p.wing = 0.06f * std::sin(t_ * 2.0f);
        const float want_lean = std::fmax(-0.45f, std::fmin(0.45f, turn_rate * std::fmin(1.0f, speed / 8.0f) * 0.35f));
        lean_ += (want_lean - lean_) * std::fmin(1.0f, dt * 6.0f);
        p.lean = lean_;
        p.hold = std::fmin(1.0f, std::fabs(lean_) / 0.2f);
        if (m.face == petride::SLEEP) p.nod = 0.25f + 0.05f * std::sin(t_ * 1.3f);
        return p;
    }

private:
    float t_ = 0, squash_ = 0, lean_ = 0;
    bool  was_air_ = false;
};

// ---------------------------------------------------------------------------------------
// The mesh

constexpr V3 kLight{0.45f, 0.80f, 0.40f};   // where the light comes from, model space

inline uint32_t Shade(uint32_t rgb, float k) {
    k = std::fmax(0.0f, std::fmin(1.25f, k));
    auto ch = [&](int s) { return (uint32_t)std::fmin(255.0f, float((rgb >> s) & 0xff) * k) << s; };
    return ch(16) | ch(8) | ch(0);
}

class Builder {
public:
    explicit Builder(std::vector<Tri>& out) : out_(out) {}
    /// The transform applied to every vertex added after it (a part's pose).
    void set_xform(const float* m3, V3 t) { std::memcpy(m_, m3, sizeof(m_)); t_ = t; }
    void identity() { static const float id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; set_xform(id, {0, 0, 0}); }
    V3 apply(V3 v) const {
        return {m_[0] * v.x + m_[1] * v.y + m_[2] * v.z + t_.x, m_[3] * v.x + m_[4] * v.y + m_[5] * v.z + t_.y,
                m_[6] * v.x + m_[7] * v.y + m_[8] * v.z + t_.z};
    }
    void tri(V3 a, V3 b, V3 c, uint32_t rgb) {
        a = apply(a), b = apply(b), c = apply(c);
        const V3 n = Norm(Cross(b - a, c - a));
        // Two-sided: the side facing the light is lit, so winding never matters.
        const float l = std::fabs(Dot(n, Norm(kLight)));
        out_.push_back({a, b, c, Shade(rgb, 0.55f + 0.55f * l)});
    }
    void quad(V3 a, V3 b, V3 c, V3 d, uint32_t rgb) { tri(a, b, c, rgb); tri(a, c, d, rgb); }
    /// A box: centre, half sizes.
    void box(V3 c, V3 h, uint32_t rgb) {
        const V3 p[8] = {{c.x - h.x, c.y - h.y, c.z - h.z}, {c.x + h.x, c.y - h.y, c.z - h.z},
                         {c.x + h.x, c.y + h.y, c.z - h.z}, {c.x - h.x, c.y + h.y, c.z - h.z},
                         {c.x - h.x, c.y - h.y, c.z + h.z}, {c.x + h.x, c.y - h.y, c.z + h.z},
                         {c.x + h.x, c.y + h.y, c.z + h.z}, {c.x - h.x, c.y + h.y, c.z + h.z}};
        quad(p[0], p[1], p[2], p[3], rgb); quad(p[4], p[5], p[6], p[7], rgb);
        quad(p[0], p[1], p[5], p[4], rgb); quad(p[3], p[2], p[6], p[7], rgb);
        quad(p[0], p[3], p[7], p[4], rgb); quad(p[1], p[2], p[6], p[5], rgb);
    }
    /// An ellipsoid (or its top half): `colour(n)` picks each triangle's colour from its outward
    /// direction in the ellipsoid's own frame.
    template <class F>
    void ellipsoid(V3 c, V3 r, int lat, int lon, F colour, bool top_half = false) {
        const float PI = 3.14159265f;
        const int   l0 = top_half ? lat / 2 : 0;
        auto pt = [&](int i, int j) {
            const float th = PI * float(i) / float(lat), ph = 2.0f * PI * float(j) / float(lon);
            return V3{std::sin(th) * std::cos(ph), std::cos(th), std::sin(th) * std::sin(ph)};
        };
        for (int i = 0; i < lat; ++i) {
            if (top_half && i >= lat - l0) break;
            for (int j = 0; j < lon; ++j) {
                const V3 a = pt(i, j), b = pt(i + 1, j), d = pt(i, j + 1), e = pt(i + 1, j + 1);
                const V3 mid = Norm(a + b + d + e);
                const uint32_t rgb = colour(mid);
                auto P = [&](V3 u) { return V3{c.x + u.x * r.x, c.y + u.y * r.y, c.z + u.z * r.z}; };
                if (i > 0) tri(P(a), P(b), P(d), rgb);
                if (i < lat - 1) tri(P(d), P(b), P(e), rgb);
            }
        }
    }
    /// A flat disc facing +x (a goggle lens), `seg` sides.
    void disc_x(V3 c, float r, int seg, uint32_t rgb) {
        const float PI = 3.14159265f;
        for (int j = 0; j < seg; ++j) {
            const float a0 = 2 * PI * j / seg, a1 = 2 * PI * (j + 1) / seg;
            tri(c, {c.x, c.y + r * std::cos(a0), c.z + r * std::sin(a0)}, {c.x, c.y + r * std::cos(a1), c.z + r * std::sin(a1)}, rgb);
        }
    }

private:
    std::vector<Tri>& out_;
    float m_[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    V3    t_{};
};

/// Rotation about x (the forward axis) then the given offset, as a 3x3 row-major + translation.
inline void RotX(float a, float* m) {
    const float c = std::cos(a), s = std::sin(a);
    const float r[9] = {1, 0, 0, 0, c, -s, 0, s, c};
    std::memcpy(m, r, sizeof(r));
}

/// Pip, posed, in model space (feet at y = 0, one unit tall, beak along +x).
inline void BuildMesh(std::vector<Tri>& out, const petride::Look& look, const Pose& p) {
    out.clear();
    Builder b(out);
    const petride::Feathers fe = petride::FeathersOf(look.colour);
    const int hat = look.hat;
    const bool on_top = hat == petride::CAP || hat == petride::HELMET || hat == petride::CROWN;
    const bool shades = hat == petride::SUNGLASSES;

    // The whole bird: squash about the feet, hop, lean into a turn, shake in a crash.
    const float sq = p.squash, sxz = 1.0f / std::sqrt(std::fmax(0.3f, sq));
    float lean[9]; RotX(p.lean, lean);
    float body[9];
    for (int i = 0; i < 9; ++i) body[i] = lean[i];
    for (int r = 0; r < 3; ++r) { body[r * 3 + 0] *= sxz; body[r * 3 + 1] *= sq; body[r * 3 + 2] *= sxz; }
    const V3 lift{0, p.hop * 0.18f, p.shake * 0.05f};
    b.set_xform(body, lift);

    // Body, belly, goggle strap.
    const float strapY0 = 0.42f, strapY1 = 0.60f;   // of the unit sphere's y
    b.ellipsoid({0, 0.50f, 0}, {0.40f, 0.46f, 0.42f}, 8, 14, [&](V3 n) {
        if (!shades && hat != petride::HELMET && n.y > strapY0 && n.y < strapY1) return 0x2b2b2bu;
        if (n.x > 0.35f && n.y < 0.05f) return fe.belly;
        return fe.body;
    });
    // Feet (not leaned: they hold the bike).
    b.box({0.10f, 0.03f - lift.y, -0.13f}, {0.09f, 0.03f, 0.04f}, 0xe8761a);
    b.box({0.10f, 0.03f - lift.y, 0.13f}, {0.09f, 0.03f, 0.04f}, 0xe8761a);

    // The face, tilted forward while asleep.
    float nod[9];
    { const float c = std::cos(p.nod), s = std::sin(p.nod); const float r[9] = {c, -s, 0, s, c, 0, 0, 0, 1};
      for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) {
          float v = 0; for (int k = 0; k < 3; ++k) v += body[i * 3 + k] * r[k * 3 + j]; nod[i * 3 + j] = v; } }
    b.set_xform(nod, lift);
    const float fx = 0.385f;   // the face's surface, forward
    // Eyes.
    const bool closed = p.face == petride::SLEEP || p.face == petride::BLINK;
    const bool wide   = p.face == petride::WOW || p.face == petride::SCARED;
    if (!shades) {
        for (float z : {-0.14f, 0.14f}) {
            if (closed) b.box({fx, 0.56f, z}, {0.012f, 0.012f, 0.055f}, 0x1b1b1b);
            else if (p.face == petride::HAPPY) b.box({fx, 0.585f, z}, {0.012f, 0.02f, 0.05f}, 0x1b1b1b);
            else if (wide) { b.box({fx - 0.005f, 0.56f, z}, {0.012f, 0.07f, 0.06f}, 0xffffff); b.box({fx + 0.006f, 0.56f, z}, {0.012f, 0.03f, 0.025f}, 0x1b1b1b); }
            else b.box({fx, 0.56f, z}, {0.012f, 0.05f, 0.035f}, 0x1b1b1b);
        }
    } else {
        b.box({fx + 0.01f, 0.57f, 0}, {0.03f, 0.065f, 0.25f}, 0x141414);
        b.box({fx + 0.035f, 0.59f, -0.12f}, {0.004f, 0.015f, 0.05f}, 0x6a7a90);
        b.box({fx + 0.035f, 0.59f, 0.12f}, {0.004f, 0.015f, 0.05f}, 0x6a7a90);
    }
    if (p.face == petride::HAPPY) for (float z : {-0.24f, 0.24f}) b.box({fx - 0.04f, 0.46f, z}, {0.01f, 0.03f, 0.045f}, 0xff8a9a);
    // Beak: open when cheering or scared.
    const float open = (p.face == petride::HAPPY || wide) ? 0.04f : 0.0f;
    b.tri({fx, 0.47f + open, -0.06f}, {fx, 0.47f + open, 0.06f}, {fx + 0.13f, 0.45f + open * 0.5f, 0}, 0xff9f1a);
    b.tri({fx, 0.47f + open, -0.06f}, {fx, 0.41f, 0}, {fx + 0.13f, 0.45f + open * 0.5f, 0}, 0xe07a10);
    b.tri({fx, 0.47f + open, 0.06f}, {fx, 0.41f, 0}, {fx + 0.13f, 0.45f + open * 0.5f, 0}, 0xe07a10);
    // Goggles pushed up (not with sunglasses), on the helmet's front when it has one.
    if (!shades) {
        const float gx = hat == petride::HELMET ? 0.46f : 0.355f, gy = hat == petride::HELMET ? 0.80f : 0.74f;
        for (float z : {-0.14f, 0.14f}) {
            b.disc_x({gx, gy, z}, 0.10f, 10, 0x2b2b2b);
            b.disc_x({gx + 0.012f, gy, z}, 0.075f, 10, 0xff7a1a);
        }
    }
    // Tuft, under any hat.
    if (!on_top) {
        b.tri({-0.02f, 0.95f, -0.03f}, {0.06f, 0.95f, -0.03f}, {0.03f, 1.06f, -0.06f}, fe.dark);
        b.tri({-0.02f, 0.95f, 0.03f}, {0.06f, 0.95f, 0.03f}, {0.03f, 1.06f, 0.06f}, fe.dark);
    }
    // Hats.
    if (hat == petride::CAP) {
        b.ellipsoid({0, 0.80f, 0}, {0.33f, 0.24f, 0.34f}, 6, 12, [](V3) { return 0xe53935u; }, true);
        b.box({0.36f, 0.81f, 0}, {0.16f, 0.015f, 0.24f}, 0xa82020);
        b.box({0, 1.04f, 0}, {0.03f, 0.02f, 0.03f}, 0xa82020);
    } else if (hat == petride::HELMET) {
        b.ellipsoid({0, 0.62f, 0}, {0.47f, 0.46f, 0.47f}, 8, 14, [](V3 n) { return std::fabs(n.z) < 0.16f ? 0x2f6fe0u : 0xf4f4f4u; }, true);
        b.box({0.40f, 0.98f, 0}, {0.13f, 0.015f, 0.26f}, 0x2f6fe0);
    } else if (hat == petride::CROWN) {
        const float PI = 3.14159265f;
        for (int j = 0; j < 10; ++j) {
            const float a0 = 2 * PI * j / 10, a1 = 2 * PI * (j + 1) / 10;
            const V3 b0{0.20f * std::cos(a0), 0.92f, 0.20f * std::sin(a0)}, b1{0.20f * std::cos(a1), 0.92f, 0.20f * std::sin(a1)};
            const V3 t0{b0.x, 1.00f, b0.z}, t1{b1.x, 1.00f, b1.z};
            b.quad(b0, b1, t1, t0, 0xc99a00);
            if (j % 2 == 0) b.tri(t0, t1, {(t0.x + t1.x) * 0.5f, 1.12f, (t0.z + t1.z) * 0.5f}, 0xffd23f);
        }
        b.box({0.20f, 0.96f, 0}, {0.015f, 0.025f, 0.025f}, 0xe53935);
    }

    // Wings at the sides: lift (flap) about the shoulder, swung forward to hold on in a turn.
    for (float side : {-1.0f, 1.0f}) {
        const float a = (p.wing + 0.05f) * side;
        float w[9]; RotX(-a, w);   // lift: rotate about the forward axis, outward
        // Hold: swing forward about the vertical axis.
        const float h = p.hold * 0.7f * side, ch = std::cos(h), sh = std::sin(h);
        const float yaw[9] = {ch, 0, -sh, 0, 1, 0, sh, 0, ch};
        float wy[9];
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) { float v = 0; for (int k = 0; k < 3; ++k) v += yaw[i * 3 + k] * w[k * 3 + j]; wy[i * 3 + j] = v; }
        float wb[9];
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) { float v = 0; for (int k = 0; k < 3; ++k) v += body[i * 3 + k] * wy[k * 3 + j]; wb[i * 3 + j] = v; }
        const V3 shoulder{0.0f, 0.60f, 0.36f * side};
        const V3 sw{body[0] * shoulder.x + body[1] * shoulder.y + body[2] * shoulder.z + lift.x,
                    body[3] * shoulder.x + body[4] * shoulder.y + body[5] * shoulder.z + lift.y,
                    body[6] * shoulder.x + body[7] * shoulder.y + body[8] * shoulder.z + lift.z};
        b.set_xform(wb, sw);
        b.ellipsoid({-0.02f, -0.12f, 0.05f * side}, {0.17f, 0.15f, 0.06f}, 4, 8, [&](V3) { return fe.dark; });
    }
}

// ---------------------------------------------------------------------------------------
// Pip's model matrix in the telemetry world

/// Column-major 4x4 (GL's layout): Pip's model space -> telemetry world, on `mount` of a bike at
/// `pos` with frame `f`, `size` S/M/L.
inline void ModelToWorld(const float* pos, const Frame& f, Mount mount, int size, float* m) {
    const Spot  s = MountSpot(mount);
    const float k = HeightM(size);
    const V3    o = V3{pos[0], pos[1], pos[2]} + f.fwd * s.fwd + f.up * s.up + f.right * s.right;
    const V3    cx = f.fwd * k, cy = f.up * k, cz = f.right * k;
    const float r[16] = {cx.x, cx.y, cx.z, 0, cy.x, cy.y, cy.z, 0, cz.x, cz.y, cz.z, 0, o.x, o.y, o.z, 1};
    std::memcpy(m, r, sizeof(r));
}

/// Where Pip's name goes in the telemetry world: just above its head.
inline V3 NameAnchor(const float* pos, const Frame& f, Mount mount, int size) {
    const Spot s = MountSpot(mount);
    return V3{pos[0], pos[1], pos[2]} + f.fwd * s.fwd + f.up * (s.up + HeightM(size) * 1.35f) + f.right * s.right;
}

}  // namespace pip3d
