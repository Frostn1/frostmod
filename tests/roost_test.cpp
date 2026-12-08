#include "../src/roost.h"
#include <cstdio>
#include <cstring>

static int failures;
#define CHECK(x, ...) do { if (!(x)) { ++failures; std::printf("FAIL %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)
using namespace roost;

static Bike BikeAt(float speed = 8) {
    Bike b; b.pos = {0, 1, 0}; b.velocity = {0, 0, speed}; b.wheelFront = b.wheelRear = speed;
    b.materialFront = b.materialRear = 1; b.rot[0] = 1; b.rot[4] = 1; b.rot[8] = 1; return b;
}
static size_t Kinds(const Sim& s, Kind k) { size_t n = 0; for (auto& p : s.particles()) if (p.alive && p.kind == k) ++n; return n; }

static void Telemetry() {
    char raw[176] = {}; float pos[3] = {1,2,3}, velocity[3] = {4,5,6}, rot[9] = {1,0,0,0,1,0,0,0,1};
    float throttle=.7f, wf=8, wr=9; int mf=2, mr=3;
    std::memcpy(raw+24,pos,12); std::memcpy(raw+36,velocity,12); std::memcpy(raw+60,rot,36);
    std::memcpy(raw+144,&throttle,4); std::memcpy(raw+160,&wf,4); std::memcpy(raw+164,&wr,4); std::memcpy(raw+168,&mf,4); std::memcpy(raw+172,&mr,4);
    Bike b; CHECK(ReadBike(raw,176,&b) && b.velocity.z==6 && b.wheelRear==9 && b.materialRear==3,"telemetry layout");
    CHECK(!ReadBike(raw,175,&b),"short telemetry accepted"); float nan=NAN; std::memcpy(raw+36,&nan,4); CHECK(!ReadBike(raw,176,&b),"non-finite telemetry accepted");
}

static void Emission() {
    Bike b = BikeAt(); Config c; c.max = 6000;
    Sim air(1, c); b.materialRear = 0; b.throttle = 1; b.wheelRear = 20; air.EmitOwn(b, 1); CHECK(Kinds(air, CLOD) + Kinds(air, SPRAY) == 0, "airborne rear emitted roost");
    Sim rolling(1, c), slipping(1, c); b = BikeAt();
    for (int i = 0; i < 4; ++i) rolling.EmitOwn(b, .25f); b.wheelRear = 18;
    for (int i = 0; i < 4; ++i) slipping.EmitOwn(b, .25f);
    CHECK(Kinds(slipping, CLOD) > Kinds(rolling, CLOD) + 100, "slip did not make more roost");
    CHECK(Kinds(rolling, DUST) > 0 && Kinds(rolling, CLOD) <= 1, "rolling should be dust, not clods");
}
static void Edges() {
    Config c; c.max = 6000; Bike b = BikeAt(0); Sim crash(2, c);
    crash.EmitOwn(b, .01f); b.crashed = true; crash.EmitOwn(b, .01f); size_t once = crash.count(); crash.EmitOwn(b, .01f);
    CHECK(crash.count() == once, "crash rising edge repeated");
    Sim land(3, c); b = BikeAt(); land.EmitOwn(b, .01f); b.materialRear = 0; land.EmitOwn(b, .3f); b.materialRear = 1; b.suspRear = 2; land.EmitOwn(b, .01f);
    CHECK(Kinds(land, CLOD) >= 15, "long landing missing");
    Sim hop(3, c); b = BikeAt(); hop.EmitOwn(b, .01f); b.materialRear = 0; hop.EmitOwn(b, .1f); b.materialRear = 1; b.suspRear = 2; hop.EmitOwn(b, .01f);
    CHECK(Kinds(hop, CLOD) == 0, "short hop burst");
}
static void PhysicsAndPool() {
    Config c; c.max = 500; Sim s(4, c); Bike b = BikeAt(); b.wheelRear = 20; s.EmitOwn(b, 1);
    CHECK(s.count() <= 500, "pool cap exceeded");
    for (int i = 0; i < 600; ++i) s.Update(.01f);
    for (auto& p : s.particles()) CHECK(!p.alive || p.pos.y >= p.ground, "particle below ground");
    CHECK(Kinds(s, CLOD) == 0, "clods survived bounce");
}
static void BuildSort() {
    Config c; c.dust = 2; Sim s(5, c); Bike b = BikeAt(14); s.EmitOwn(b, 1);
    std::vector<Vertex> v; v.reserve(10000); s.Build({1,0,0}, {0,1,0}, {0,0,-20}, v);
    size_t solids = (Kinds(s, CLOD) + Kinds(s, SPRAY)) * 4; float last = 1e30f;
    for (size_t i = solids; i < v.size(); i += 4) { float z = v[i].z + 20; float d = z*z; CHECK(d <= last + .01f, "dust not far to near"); last = d; }
}
static void Mud() {
    Config dry, mud; dry.max = mud.max = 6000; mud.wet = 1; Bike b = BikeAt(); b.wheelRear = 18; b.throttle = 1;
    Sim d(9, dry), m(9, mud);
    for (int i = 0; i < 4; ++i) { d.EmitOwn(b, .25f); m.EmitOwn(b, .25f); }
    CHECK(Kinds(d, DUST) > 0 && Kinds(m, DUST) == 0, "mud still dusts: %zu", Kinds(m, DUST));
    float dc = 0, mc = 0;
    for (auto& p : d.particles()) if (p.alive && p.kind == CLOD) { dc = p.colour.r; break; }
    for (auto& p : m.particles()) if (p.alive && p.kind == CLOD) { mc = p.colour.r; break; }
    CHECK(mc > 0 && mc < dc * .7f, "mud clods not darker: %g vs %g", mc, dc);
    for (int i = 0; i < 300; ++i) m.Update(.01f);
    for (auto& p : m.particles()) CHECK(!(p.alive && p.kind == CLOD && p.bounced), "mud clod bounced");
}
static void OtherAndCfg() {
    Config c; c.max = 6000; Sim s(6, c); s.EmitOther(7, {0,1,0}, false, 0); s.EmitOther(7, {0,1,2}, false, .1f);
    CHECK(Kinds(s, DUST) > 0, "other rider position delta made no dust"); size_t n = s.count();
    s.EmitOther(8, {0,1,0}, false, 0); s.EmitOther(8, {0,2,2}, false, .1f); s.EmitOther(8, {0,4,4}, false, .2f);
    CHECK(s.count() == n, "airborne other emitted: %zu -> %zu", n, s.count());
    Config a; a.on=true; a.amt=.4f; a.dust=1.8f; a.crash=false; a.others=false; a.max=777; a.back=1.1f; a.down=.3f; a.debug=true; a.wet=.6f;
    std::string text = CfgLines(a); Config out; size_t p=0;
    while (p < text.size()) { size_t e=text.find('\n',p); std::string line=text.substr(p,e-p+1); CHECK(ParseCfgLine(line.c_str(),out), "cfg line rejected"); p=e+1; }
    CHECK(out == a, "cfg round trip");
}
int main() { Telemetry(); Emission(); Edges(); PhysicsAndPool(); BuildSort(); Mud(); OtherAndCfg(); if (failures) return 1; std::puts("roost: all passed"); }
