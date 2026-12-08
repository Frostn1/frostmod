#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace roost {

constexpr float kPi = 3.14159265358979323846f;

struct Vec3 { float x = 0, y = 0, z = 0; };
inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3& operator+=(Vec3& a, Vec3 b) { a = a + b; return a; }
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Length(Vec3 a) { return std::sqrt(Dot(a, a)); }
inline Vec3 Normal(Vec3 a, Vec3 fallback = {0, 0, 1}) {
    const float n = Length(a);
    return n > 1e-5f ? a * (1.0f / n) : fallback;
}
inline Vec3 Cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float Clamp(float v, float lo, float hi) {
    if (!std::isfinite(v)) return lo;
    return v < lo ? lo : v > hi ? hi : v;
}

struct Colour { float r = 0.42f, g = 0.33f, b = 0.24f; };

struct Config {
    bool on = false;
    float amt = 1, dust = 1;
    bool crash = true, others = true;
    int max = 2000;
    float back = 0.72f, down = 0.2f;
    bool debug = false;   // roostdebug=1: one log line a second
    bool heat = true;     // exhaust heat shimmer
    float wet = 0;        // 0 dry dirt .. 1 mud: no dust, darker heavier clods that stick
    bool operator==(const Config& o) const {
        return on == o.on && heat == o.heat && amt == o.amt && dust == o.dust && crash == o.crash && others == o.others &&
               max == o.max && back == o.back && down == o.down && debug == o.debug && wet == o.wet;
    }
};

inline void Sanitize(Config& c) {
    c.amt = Clamp(c.amt, 0, 2); c.dust = Clamp(c.dust, 0, 2);
    c.max = c.max < 500 ? 500 : c.max > 6000 ? 6000 : c.max;
    c.back = Clamp(c.back, 0, 2); c.down = Clamp(c.down, 0, 2); c.wet = Clamp(c.wet, 0, 1);
}

inline bool ParseCfgLine(const char* line, Config& c) {
    if (!line || std::strncmp(line, "roost", 5) != 0) return false;
    float f; int v;
    if (std::sscanf(line, "roostamt=%f", &f) == 1) c.amt = f;
    else if (std::sscanf(line, "roostdust=%f", &f) == 1) c.dust = f;
    else if (std::sscanf(line, "roostmax=%d", &v) == 1) c.max = v;
    else if (std::sscanf(line, "roostback=%f", &f) == 1) c.back = f;
    else if (std::sscanf(line, "roostdown=%f", &f) == 1) c.down = f;
    else if (std::sscanf(line, "roostcrash=%d", &v) == 1) c.crash = v == 1;
    else if (std::sscanf(line, "roostothers=%d", &v) == 1) c.others = v == 1;
    else if (std::sscanf(line, "roostdebug=%d", &v) == 1) c.debug = v == 1;
    else if (std::sscanf(line, "roostheat=%d", &v) == 1) c.heat = v == 1;
    else if (std::sscanf(line, "roostwet=%f", &f) == 1) c.wet = f;
    else if (std::sscanf(line, "roost=%d", &v) == 1) c.on = v == 1;
    else return false;
    Sanitize(c);
    return true;
}

inline std::string CfgLines(const Config& c) {
    const Config d;
    std::string s; char b[64];
    auto put = [&](const char* key, float v, float stock) {
        if (v == stock) return;
        std::snprintf(b, sizeof(b), "%s=%g\n", key, double(v)); s += b;
    };
    if (c.on) s += "roost=1\n";
    put("roostamt", c.amt, d.amt); put("roostdust", c.dust, d.dust);
    if (!c.crash) s += "roostcrash=0\n";
    if (!c.others) s += "roostothers=0\n";
    if (c.max != d.max) { std::snprintf(b, sizeof(b), "roostmax=%d\n", c.max); s += b; }
    put("roostback", c.back, d.back); put("roostdown", c.down, d.down);
    if (c.debug) s += "roostdebug=1\n";
    if (!c.heat) s += "roostheat=0\n";
    put("roostwet", c.wet, d.wet);
    return s;
}

struct Bike {
    Vec3 pos, velocity;
    float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float suspFront = 0, suspRear = 0;
    bool crashed = false;
    float throttle = 0, wheelFront = 0, wheelRear = 0;
    int materialFront = 0, materialRear = 0;
};

inline bool ReadBike(const void* data, int size, Bike* out) {
    if (!data || size < 176 || !out) return false;
    const char* p = static_cast<const char*>(data); Bike b; int crashed;
    std::memcpy(&b.pos, p + 24, 12); std::memcpy(&b.velocity, p + 36, 12);
    std::memcpy(b.rot, p + 60, 36); std::memcpy(&b.suspFront, p + 128, 4);
    std::memcpy(&b.suspRear, p + 132, 4); std::memcpy(&crashed, p + 136, 4);
    std::memcpy(&b.throttle, p + 144, 4); std::memcpy(&b.wheelFront, p + 160, 4);
    std::memcpy(&b.wheelRear, p + 164, 4); std::memcpy(&b.materialFront, p + 168, 4);
    std::memcpy(&b.materialRear, p + 172, 4);
    const float values[] = {b.pos.x, b.pos.y, b.pos.z, b.velocity.x, b.velocity.y, b.velocity.z,
        b.rot[0], b.rot[1], b.rot[2], b.rot[3], b.rot[4], b.rot[5], b.rot[6], b.rot[7], b.rot[8],
        b.suspFront, b.suspRear, b.throttle, b.wheelFront, b.wheelRear};
    for (float v : values) if (!std::isfinite(v)) return false;
    b.crashed = crashed != 0; b.throttle = Clamp(b.throttle, 0, 1);
    *out = b; return true;
}

enum Kind { CLOD, SPRAY, DUST };
struct Particle {
    Kind kind = CLOD; Vec3 pos, vel; Colour colour; float ground = 0, age = 0, life = 0, size = 0;
    bool bounced = false, alive = false; unsigned long long born = 0;
};
struct Vertex { float x, y, z, u, v, r, g, b, a; };
struct Emitted { unsigned clod = 0, spray = 0, dust = 0; };

class Sim {
    Config cfg_;
    std::vector<Particle> pool_;
    mutable std::vector<int> dustOrder_;
    unsigned rng_ = 1; unsigned long long serial_ = 0;
    float ownCarry_ = 0, dustCarry_[2] = {};
    bool haveOwn_ = false, prevCrash_ = false, touching_[2] = {};
    float air_[2] = {};
    int forwardAxis_ = 2;
    bool forwardNegative_ = false;
    struct OtherState {
        bool used = false; int id = 0; Vec3 pos, velocity, fwd{0, 0, 1}; float time = 0, speed = 0;
        bool crashed = false; Vec3 history[3]; int samples = 0; float dustCarry = 0, roostCarry = 0;
    } others_[64];
    Emitted emitted_;

    float Dust() const { return cfg_.dust * (1 - cfg_.wet); }

    float Rand() { rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5; return (rng_ & 0xffffff) / 16777216.0f; }
    float Range(float a, float b) { return a + (b - a) * Rand(); }
    Vec3 RandomUnit() {
        const float y = Range(-1, 1), a = Range(0, 2 * kPi), q = std::sqrt((std::max)(0.0f, 1 - y * y));
        return {q * std::cos(a), y, q * std::sin(a)};
    }
    Particle& Slot() {
        for (Particle& p : pool_) if (!p.alive) return p;
        return *std::min_element(pool_.begin(), pool_.end(), [](const Particle& a, const Particle& b) { return a.born < b.born; });
    }
    void Spawn(Kind kind, Vec3 pos, Vec3 vel, float ground, Colour c, float size = 0) {
        if (pool_.empty()) return;
        Particle& p = Slot(); p = Particle{}; p.kind = kind; p.pos = pos; p.vel = vel; p.ground = ground;
        p.colour = c; p.alive = true; p.born = ++serial_;
        if (kind == CLOD) { p.size = (size > 0 ? size : Range(.04f, .10f)) * (1 + .6f * cfg_.wet); p.life = 4; ++emitted_.clod; }
        else if (kind == SPRAY) { p.size = size > 0 ? size : Range(.025f, .05f); p.life = Range(.5f, 1.1f); ++emitted_.spray; }
        else { p.size = size > 0 ? size : .3f; p.life = Range(1.8f, 3.5f); ++emitted_.dust; }
    }
    Colour KindColour(Colour c, Kind k) const {
        const float mud = 1 - .4f * cfg_.wet;
        if (k == CLOD) return {c.r * .75f * mud, c.g * .75f * mud, c.b * .75f * mud};
        if (k == SPRAY) return {c.r * .85f * mud, c.g * .85f * mud, c.b * .85f * mud};
        return {c.r * .65f + .75f * .35f, c.g * .65f + .75f * .35f, c.b * .65f + .75f * .35f};
    }
    void Burst(Vec3 pos, Vec3 base, float ground, Colour c, int solids, int dust, bool largeDust) {
        for (int i = 0; i < solids; ++i) {
            const Kind k = (serial_ & 1) ? CLOD : SPRAY; Vec3 v = RandomUnit() * Range(1, 5); v.y = std::fabs(v.y) + Range(1, 3);
            Spawn(k, pos, base + v, ground, KindColour(c, k));
        }
        for (int i = 0; i < dust; ++i) Spawn(DUST, pos, base * .25f + RandomUnit() * Range(.2f, 1.2f), ground, KindColour(c, DUST), largeDust ? .8f : 0);
    }
    void WheelDust(Vec3 contact, Vec3 velocity, float speed, float dt, int wheel, Colour c) {
        dustCarry_[wheel] += Dust() * 14 * Clamp(speed / 14, 0, 1.2f) * dt;
        const int n = int(dustCarry_[wheel]); dustCarry_[wheel] -= n;
        for (int i = 0; i < n; ++i) Spawn(DUST, contact, velocity * .25f + RandomUnit() * .5f + Vec3{0, Range(.3f, .9f), 0}, contact.y, KindColour(c, DUST));
    }

public:
    Vec3 Forward(const Bike& b) {
        Vec3 v = b.velocity; v.y = 0;
        if (Length(v) > 2) {
            Vec3 f = Normal(v);
            float best = -1e9f;
            for (int axis = 0; axis < 6; ++axis) {
                Vec3 a = axis < 3 ? Vec3{b.rot[axis], b.rot[3 + axis], b.rot[6 + axis]}
                                  : Vec3{b.rot[(axis - 3) * 3], b.rot[(axis - 3) * 3 + 1], b.rot[(axis - 3) * 3 + 2]};
                const float dot = Dot(Normal(a), f), d = std::fabs(dot);
                if (d > best) best = d, forwardAxis_ = axis, forwardNegative_ = dot < 0;
            }
            return f;
        }
        Vec3 f = forwardAxis_ < 3 ? Vec3{b.rot[forwardAxis_], b.rot[3 + forwardAxis_], b.rot[6 + forwardAxis_]}
                                  : Vec3{b.rot[(forwardAxis_ - 3) * 3], b.rot[(forwardAxis_ - 3) * 3 + 1], b.rot[(forwardAxis_ - 3) * 3 + 2]};
        if (forwardNegative_) f = f * -1; f.y = 0;
        return Normal(f);
    }
    explicit Sim(unsigned seed = 1, Config cfg = {}) : cfg_(cfg), rng_(seed ? seed : 1) { Sanitize(cfg_); pool_.resize(cfg_.max); dustOrder_.reserve(cfg_.max); }
    void SetConfig(Config c) {
        Sanitize(c); cfg_ = c;
        if ((int)pool_.size() != cfg_.max) { pool_.resize(cfg_.max); dustOrder_.reserve(cfg_.max); }
    }
    const char* forwardAxisName() const {
        static const char* const names[] = {"column x", "column y", "column z", "row x", "row y", "row z"};
        return names[forwardAxis_];
    }
    Emitted emitted() const { return emitted_; }
    void ClearEmitted() { emitted_ = {}; }
    size_t count() const { size_t n = 0; for (const Particle& p : pool_) if (p.alive) ++n; return n; }
    const std::vector<Particle>& particles() const { return pool_; }

    void EmitOwn(const Bike& b, float dt, Colour colour = {}) {
        dt = Clamp(dt, 0, .25f); const Vec3 up{0, 1, 0}, fwd = Forward(b);
        const float fwdSpeed = Dot(b.velocity, fwd), speed = (std::max)(0.0f, fwdSpeed);
        const bool touch[2] = {b.materialFront != 0, b.materialRear != 0};
        const Vec3 contact[2] = {b.pos + fwd * .75f - up * cfg_.down, b.pos - fwd * cfg_.back - up * cfg_.down};
        if (touch[1]) {
            const float slip = b.wheelRear - fwdSpeed;
            ownCarry_ += cfg_.amt * (55 * Clamp(slip, 0, 12) + 30 * b.throttle * Clamp(speed / 12, 0, 1)) * dt;
            const int n = int(ownCarry_); ownCarry_ -= n; Vec3 side = Normal(Cross(up, fwd), {1, 0, 0});
            for (int i = 0; i < n; ++i) {
                const Kind k = (serial_ & 1) ? CLOD : SPRAY; const float thrown = b.wheelRear * Range(.35f, .65f) * (1 - .25f * cfg_.wet), climb = Range(35, 70) * kPi / 180, fan = Range(-14, 14) * kPi / 180;
                const float back = thrown * std::cos(climb);   // a steep rooster tail stays in the chase camera's view
                Vec3 vel = b.velocity - fwd * (back * std::cos(fan)) + up * (thrown * std::sin(climb)) + side * (back * std::sin(fan));
                Spawn(k, contact[1] + side * Range(-.08f, .08f), vel, contact[1].y, KindColour(colour, k));
                if (i % 2 == 0 && Dust() > 0)   // the plume a spinning wheel leaves hanging behind it
                    Spawn(DUST, contact[1], b.velocity * .3f - fwd * Range(1, 3) + side * Range(-.8f, .8f) + up * Range(1, 2.5f), contact[1].y, KindColour(colour, DUST), Range(.4f, .8f));
            }
        }
        for (int w = 0; w < 2; ++w) {
            if (!touch[w]) air_[w] += dt;
            else {
                if (haveOwn_ && !touching_[w] && air_[w] >= .25f && std::fabs(w ? b.suspRear : b.suspFront) > 1.2f) {
                    for (int i = 0; i < int(30 * cfg_.amt); ++i) { Vec3 v = RandomUnit() * Range(1, 4); v.y = std::fabs(v.y) + Range(.5f, 2); Spawn(CLOD, contact[w], b.velocity * .25f + v, contact[w].y, KindColour(colour, CLOD)); }
                    for (int i = 0; i < int(24 * Dust()); ++i) Spawn(DUST, contact[w], b.velocity * .25f + RandomUnit(), contact[w].y, KindColour(colour, DUST));
                }
                air_[w] = 0; WheelDust(contact[w] - fwd * .1f, b.velocity, speed, dt, w, colour);
            }
            touching_[w] = touch[w];
        }
        if (cfg_.crash && haveOwn_ && !prevCrash_ && b.crashed)
            Burst(b.pos, b.velocity * .5f, b.pos.y - cfg_.down, colour, int(120 * cfg_.amt), int(30 * Dust()), true);
        prevCrash_ = b.crashed; haveOwn_ = true;
    }

    void EmitOther(int id, Vec3 pos, bool crashed, float time, Colour colour = {}) {
        OtherState* s = nullptr;
        for (OtherState& x : others_) if (x.used && x.id == id) { s = &x; break; }
        if (!s) for (OtherState& x : others_) if (!x.used) { s = &x; x.used = true; x.id = id; x.pos = pos; x.time = time; x.crashed = crashed; x.history[0] = x.history[1] = pos; x.samples = 1; return; }
        if (!s || time <= s->time) return;
        const float sampleDt = time - s->time, emitDt = Clamp(sampleDt, 0, .25f); Vec3 velocity = (pos - s->pos) * (1.0f / sampleDt);
        velocity = s->velocity * .55f + velocity * .45f; Vec3 flat = velocity; flat.y = 0;
        const float speed = Length(flat), accel = (speed - s->speed) / sampleDt;
        bool airborne = std::fabs(velocity.y) > 2.5f;
        if (s->samples >= 2) {
            const float vy0 = (s->history[1].y - s->history[0].y) / sampleDt;
            const float vy1 = (pos.y - s->history[1].y) / sampleDt;
            airborne = std::fabs(vy1 - (vy0 - 9.81f * sampleDt)) > 2.5f || std::fabs(velocity.y) > 2.5f;
        }
        if (speed > 2) s->fwd = Normal(flat);
        const Vec3 contact = pos - s->fwd * cfg_.back + Vec3{0, -cfg_.down, 0};
        if (!airborne) {
            s->dustCarry += Dust() * 28 * Clamp(speed / 14, 0, 1.2f) * emitDt;
            int dn = int(s->dustCarry); s->dustCarry -= dn;
            for (int i = 0; i < dn; ++i) Spawn(DUST, contact, velocity * .25f + RandomUnit() * .5f, contact.y, KindColour(colour, DUST));
            s->roostCarry += cfg_.amt * 55 * Clamp(accel, 0, 12) * emitDt;
            const int n = int(s->roostCarry); s->roostCarry -= n;
            if (accel > .6f && speed > 3) for (int i = 0; i < n; ++i) {
                Kind k = (serial_ & 1) ? CLOD : SPRAY; Spawn(k, contact, velocity - s->fwd * Range(2, 7) + Vec3{0, Range(.5f, 3), 0}, contact.y, KindColour(colour, k));
            }
        }
        if (cfg_.crash && !s->crashed && crashed) Burst(pos, velocity * .5f, contact.y, colour, int(120 * cfg_.amt), int(30 * Dust()), true);
        s->history[0] = s->history[1]; s->history[1] = pos; s->samples = (std::min)(3, s->samples + 1);
        s->pos = pos; s->velocity = velocity; s->speed = speed; s->time = time; s->crashed = crashed;
    }

    void Update(float dt) {
        dt = Clamp(dt, 0, .1f);
        for (Particle& p : pool_) if (p.alive) {
            p.age += dt; if (p.age >= p.life) { p.alive = false; continue; }
            if (p.kind == DUST) {
                const float drag = std::pow(.5f, dt / .4f); p.vel = p.vel * drag; p.vel.y += .35f * dt;
            } else { p.vel = p.vel * std::pow(.94f, dt); p.vel.y -= 9.81f * dt; }
            p.pos += p.vel * dt;
            if (p.pos.y < p.ground) {
                p.pos.y = p.ground;
                if (p.kind == CLOD && !p.bounced && cfg_.wet < .5f) { p.bounced = true; p.vel.y = std::fabs(p.vel.y) * .25f; }
                else if (p.kind != DUST) p.alive = false;
                else p.vel.y = (std::max)(0.0f, p.vel.y);
            }
        }
    }

    void Build(Vec3 right, Vec3 up, Vec3 camera, std::vector<Vertex>& out) const {
        dustOrder_.clear();
        for (int i = 0; i < (int)pool_.size(); ++i) if (pool_[i].alive && pool_[i].kind == DUST) dustOrder_.push_back(i);
        std::sort(dustOrder_.begin(), dustOrder_.end(), [&](int a, int b) { return Dot(pool_[a].pos - camera, pool_[a].pos - camera) > Dot(pool_[b].pos - camera, pool_[b].pos - camera); });
        auto quad = [&](const Particle& p) {
            float size = p.kind == DUST ? p.size + (2.5f - p.size) * (p.age / p.life) : p.size;
            Vec3 r = right * size, u = up * size;
            if (p.kind == SPRAY) {
                Vec3 screen = p.vel - Normal(p.pos - camera) * Dot(p.vel, Normal(p.pos - camera));
                if (Length(screen) > .01f) u = Normal(screen) * (size + Length(p.vel) * .03f);
            }
            const int cell = p.kind == CLOD ? ((p.born & 2) ? 1 : 3) : p.kind == SPRAY ? 2 : 0;
            const float u0 = (cell & 1) * .5f, v0 = (cell >> 1) * .5f, u1 = u0 + .5f, v1 = v0 + .5f;
            float alpha = 1;
            if (p.kind == DUST) { const float q = p.age / p.life; alpha = q < .15f ? q / .15f * .38f : .38f * (1 - (q - .15f) / .85f); }
            const Vec3 q[4] = {p.pos-r-u, p.pos+r-u, p.pos+r+u, p.pos-r+u}; const float uv[8] = {u0,v0,u1,v0,u1,v1,u0,v1};
            for (int i = 0; i < 4; ++i) out.push_back({q[i].x,q[i].y,q[i].z,uv[i*2],uv[i*2+1],p.colour.r,p.colour.g,p.colour.b,alpha});
        };
        for (const Particle& p : pool_) if (p.alive && p.kind != DUST) quad(p);
        for (int i : dustOrder_) quad(pool_[i]);
    }
};

} // namespace roost
