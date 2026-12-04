// src/floatscreen.h: where the floating screen sits and faces, and its settings lines.
#include "../src/floatscreen.h"
#include "../src/coachline.h"

#include <cstdio>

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

using namespace floatscreen;

static bool Near(float a, float b) { return std::fabs(a - b) < 1e-3f; }

static void Matrix_() {
    float m[16];
    Place p; p.right = 0.1f; p.up = 0.2f; p.ahead = 0.3f; p.pitch = 0; p.yaw = 0;
    ModelMatrix(p, 0, 1.0f, -0.4f, m);
    CHECK(Near(m[12], -0.1f) && Near(m[13], 1.2f) && Near(m[14], -0.7f), "centre %.3f %.3f %.3f: right is -X, ahead -Z",
          m[12], m[13], m[14]);
    CHECK(Near(m[0], -1) && Near(m[5], 1) && Near(m[10], 1), "pitch 0 yaw 0: picture unmirrored, face toward the rider (+Z)");

    p.pitch = 90;
    ModelMatrix(p, 0, 0, 0, m);
    CHECK(Near(m[9], 1) && Near(m[6], -1), "pitch 90: face up, its top toward the front wheel");

    p.pitch = 0; p.yaw = 30;
    ModelMatrix(p, 0, 0, 0, m);
    CHECK(m[8] < -0.49f && m[8] > -0.51f, "yaw 30: the face turns to the rider's right, -X (n.x %.3f)", m[8]);
    const float* u = m; const float* v = m + 4; const float* n = m + 8;
    CHECK(Near(u[0] * v[0] + u[1] * v[1] + u[2] * v[2], 0) && Near(u[0] * n[0] + u[1] * n[1] + u[2] * n[2], 0),
          "axes stay square");
}

// The quick spots face the rider: the face's normal points within 20 degrees of the rider's
// eye standing and sitting (measured on the rig from the hands: 0.38 m and 0.23 m up, 0.27 m
// back), each side spot turns inward, and every corner stays within 40 degrees of straight ahead
// (at about 60 the rider camera's 16:9 frame cut the old side spots in half).
static void Spots_() {
    int n = 0;
    const Place* s = Spots(&n, false);
    CHECK(n == 3, "three quick spots");
    const float eyes[2][2] = {{0.38f, 0.27f}, {0.23f, 0.275f}};
    for (int i = 0; i < n; ++i) {
        float m[16];
        ModelMatrix(s[i], 0, 0, 0, m);
        for (const auto& eye : eyes) {
            const float e[3] = {-m[12], eye[0] - m[13], eye[1] - m[14]};
            const float len = std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
            const float c = (m[8] * e[0] + m[9] * e[1] + m[10] * e[2]) / len;
            CHECK(c > std::cos(20 * 0.017453293f), "%s: %.0f degrees off the eye %.2f m up", SpotName(i, false),
                  std::acos(c) * 57.29578f, eye[0]);
            for (const float su : {-0.5f, 0.5f})
                for (const float sv : {-0.25f, 0.25f}) {
                    const float w = s[i].width;
                    const float x = m[12] + (su * m[0] + sv * m[4]) * w, z = m[14] + (su * m[2] + sv * m[6]) * w;
                    const float side = std::atan2(std::fabs(x), eye[1] - z) * 57.29578f;
                    CHECK(side < 40, "%s: a corner %.0f degrees to the side", SpotName(i, false), side);
                }
        }
        if (s[i].right != 0) CHECK((s[i].right < 0) == (m[8] < 0), "%s turns toward the middle", SpotName(i, false));
    }
}

// In the view: the picture unmirrored, x to the right as eye space has it, ahead down -Z. The
// quick spots face the eye and all of each is inside the game's own 16:9 frustum (half-heights
// 0.010 at 0.023 m, coachline.h), with room to spare.
static void View_() {
    float m[16];
    Place p; p.right = 0.1f; p.up = -0.1f; p.ahead = 0.5f; p.pitch = 0; p.yaw = 0;
    ViewMatrix(p, m);
    CHECK(Near(m[12], 0.1f) && Near(m[13], -0.1f) && Near(m[14], -0.5f), "centre %.3f %.3f %.3f", m[12], m[13], m[14]);
    CHECK(Near(m[0], 1) && Near(m[5], 1) && Near(m[10], 1), "picture unmirrored, facing the eye");
    int n = 0;
    const Place* s = Spots(&n, true);
    const float tv = 0.010f / 0.023f, th = tv * 16 / 9;
    for (int i = 0; i < n; ++i) {
        ViewMatrix(s[i], m);
        const float len = std::sqrt(m[12] * m[12] + m[13] * m[13] + m[14] * m[14]);
        const float c = -(m[8] * m[12] + m[9] * m[13] + m[10] * m[14]) / len;
        CHECK(c > std::cos(10 * 0.017453293f), "view spot %d: %.0f degrees off the eye", i, std::acos(c) * 57.29578f);
        for (const float su : {-0.5f, 0.5f})
            for (const float sv : {-0.25f, 0.25f}) {
                const float w = s[i].width;
                const float x = m[12] + (su * m[0] + sv * m[4]) * w, y = m[13] + (su * m[1] + sv * m[5]) * w,
                            z = m[14] + (su * m[2] + sv * m[6]) * w;
                CHECK(z < 0 && std::fabs(x / -z) < 0.85f * th && std::fabs(y / -z) < 0.85f * tv,
                      "view spot %d: a corner at %.2f %.2f of the frame", i, x / -z / th, y / -z / tv);
            }
    }
}

// On the bike, leaning into the screen fades it out before the near plane cuts it.
static void Fade_() {
    CHECK(Near(NearFade(0, 0, 0.3f, 0.22f), 1), "30 cm in front: all of it");
    CHECK(Near(NearFade(0, 0, 0.03f, 0.22f), 0), "3 cm: none");
    CHECK(NearFade(0, 0, 0.08f, 0.22f) > 0.3f && NearFade(0, 0, 0.08f, 0.22f) < 0.7f, "8 cm: half way");
    CHECK(Near(NearFade(0.3f, 0, 0.03f, 0.22f), 1), "3 cm off its plane but beside it: all of it");
}

// A point drawn on the screen, through the camera, back onto the screen: the mouse lands on the
// picture where it is drawn. Off the picture and behind the eye are no hit.
static void Hit_() {
    Place p; p.pitch = 20; p.yaw = 15;
    coachline::Mat4 sm, proj, inv;
    ModelMatrix(p, 0.05f, -0.3f, -0.6f, sm.m);   // the grips, in front of and below the eye
    CHECK(coachline::Frustum(-0.1, 0.1, -0.0563, 0.0563, 0.1, 100, proj), "a 16:9 frustum");
    const coachline::Mat4 pm = coachline::Mul(proj, sm);
    CHECK(coachline::Inverse(pm, inv), "invertible");
    const float lx = 0.06f, ly = -0.02f;
    float c[4];
    for (int r = 0; r < 4; ++r) c[r] = pm.m[r] * lx + pm.m[4 + r] * ly + pm.m[12 + r];
    float x = 0, y = 0, u = 0, v = 0;
    CHECK(Plane(inv.m, c[0] / c[3], c[1] / c[3], &x, &y) && Near(x, lx) && Near(y, ly), "back on the face at %.3f %.3f", x, y);
    CHECK(Uv(x, y, p.width, &u, &v) && Near(u, (lx + p.width / 2) / p.width) && Near(v, (p.width / 4 - ly) / (p.width / 2)),
          "uv %.3f %.3f, top left first", u, v);
    CHECK(Uv(-p.width / 2, p.width / 4, p.width, &u, &v) && Near(u, 0) && Near(v, 0), "top left corner is 0,0");
    CHECK(!Uv(p.width, 0, p.width, &u, &v), "beside the picture: off it");
    coachline::Mat4 back, binv;
    ModelMatrix(p, 0, 0, 0.6f, back.m);           // the screen behind the eye
    CHECK(coachline::Inverse(coachline::Mul(proj, back), binv), "invertible");
    CHECK(!Plane(binv.m, 0, 0, &x, &y), "a screen behind the eye is never hit");
}

// The tablet's picture, drawn by the steer object's matrix (here tipped back and turned, as when
// steering) from its corners as model.edf stores them: every corner and the middle of the drawn
// picture come back from the mouse as that spot's uv, top left 0,0.
static void Tablet_() {
    coachline::Mat4 steer, fm, proj, inv;
    const float a = 0.45f, b = 0.3f;   // rake-like tip about x, a turn of the bars about y
    const float m[16] = {std::cos(b), 0, -std::sin(b), 0, std::sin(a) * std::sin(b), std::cos(a), std::sin(a) * std::cos(b), 0,
                         std::cos(a) * std::sin(b), -std::sin(a), std::cos(a) * std::cos(b), 0, 0.02f, -0.6f, -0.55f, 1};
    std::memcpy(steer.m, m, sizeof(m));
    FaceMatrix(kTabletTL, kTabletTR, kTabletBL, fm.m);
    CHECK(coachline::Frustum(-0.1, 0.1, -0.0563, 0.0563, 0.1, 100, proj), "a 16:9 frustum");
    const coachline::Mat4 drawn = coachline::Mul(proj, steer);
    CHECK(coachline::Inverse(coachline::Mul(drawn, fm), inv), "invertible");
    float br[3];
    for (int k = 0; k < 3; ++k) br[k] = kTabletTR[k] + kTabletBL[k] - kTabletTL[k];
    const struct { const float* p; float u, v; } spots[] = {{kTabletTL, 0, 0}, {kTabletTR, 1, 0}, {kTabletBL, 0, 1}, {br, 1, 1}};
    float mid[3] = {0, 0, 0};
    for (const auto& sp : spots) {
        float c[4];
        for (int r = 0; r < 4; ++r) c[r] = drawn.m[r] * sp.p[0] + drawn.m[4 + r] * sp.p[1] + drawn.m[8 + r] * sp.p[2] + drawn.m[12 + r];
        float x = 0, y = 0, u = 0, v = 0;
        CHECK(Plane(inv.m, c[0] / c[3], c[1] / c[3], &x, &y), "corner %.0f %.0f hit", sp.u, sp.v);
        Uv(x * 0.999f, y * 0.999f, kTabletWidth, &u, &v);
        CHECK(Near(u, sp.u) && Near(v, sp.v), "corner %.0f %.0f at uv %.3f %.3f", sp.u, sp.v, u, v);
        for (int k = 0; k < 3; ++k) mid[k] += sp.p[k] / 4;
    }
    float c[4], x = 0, y = 0, u = 0, v = 0;
    for (int r = 0; r < 4; ++r) c[r] = drawn.m[r] * mid[0] + drawn.m[4 + r] * mid[1] + drawn.m[8 + r] * mid[2] + drawn.m[12 + r];
    CHECK(Plane(inv.m, c[0] / c[3], c[1] / c[3], &x, &y) && Uv(x, y, kTabletWidth, &u, &v) && Near(u, 0.5f) && Near(v, 0.5f),
          "the middle at uv %.3f %.3f", u, v);
}

// A drag moves the screen along its own face: across is the rider's right turned by the yaw, up
// is tipped back by the pitch, so the face never leaves the plane the mouse grabbed.
static void Slide_() {
    Place p; p.pitch = 30; p.yaw = 0;
    Slide(p, 0.1f, 0);
    CHECK(Near(p.right, 0.1f) && Near(p.up, Place().up) && Near(p.ahead, Place().ahead), "across: right only");
    p = Place(); p.pitch = 30; p.yaw = 0;
    Slide(p, 0, 0.1f);
    CHECK(Near(p.up - Place().up, 0.1f * 0.8660254f) && Near(p.ahead - Place().ahead, 0.05f),
          "up a face tipped back 30: up and ahead (%.3f %.3f)", p.up - Place().up, p.ahead - Place().ahead);
    p = Place(); p.pitch = 0; p.yaw = 90;
    Slide(p, 0.1f, 0);
    CHECK(Near(p.right, 0) && Near(p.ahead - Place().ahead, 0.1f), "turned to the right: across goes ahead");
}

static void Cfg_() {
    Config c;
    CHECK(CfgLines(c).empty(), "off at the default spot: nothing to save");
    c.on = true; c.at.right = -0.3f; c.at.yaw = 25;
    Config r;
    const std::string s = CfgLines(c);
    size_t at = 0;
    while (at < s.size()) {
        const size_t e = s.find('\n', at);
        CHECK(ParseCfgLine(s.substr(at, e - at).c_str(), r), "own line %s read back", s.substr(at, e - at).c_str());
        at = e + 1;
    }
    CHECK(r.on && Near(r.at.right, -0.3f) && Near(r.at.yaw, 25) && Near(r.at.up, c.at.up), "round trip");
    Config k;
    CHECK(ParseCfgLine("screenw=9\n", k) && Near(k.at.width, 0.6f), "a huge screen is cut to 0.6 m");
    CHECK(ParseCfgLine("screenpitch=abc\n", k) && Near(k.at.pitch, Place().pitch), "not a number: kept");
    CHECK(!ParseCfgLine("screenshot=1\n", k) && !ParseCfgLine("pet=1\n", k), "other keys are not ours");
    CHECK(ParseCfgLine("screen=2\n", k) && !k.on, "only screen=1 turns it on");
    CHECK(!k.bike, "fixed in the view unless set to the bike");
    Config b;
    b.bike = true; b.view.right = 0.2f;
    Config rb;
    const std::string sb = CfgLines(b);
    for (size_t a = 0, e; a < sb.size(); a = e + 1) e = sb.find('\n', a), ParseCfgLine(sb.substr(a, e - a).c_str(), rb);
    CHECK(rb.bike && Near(rb.view.right, 0.2f) && Near(rb.at.right, b.at.right), "anchor and both spots read back");
    CHECK(ParseCfgLine("viewz=0.05\n", k) && Near(k.view.ahead, 0.2f), "in the view never nearer than 0.2 m");
}

int main() {
    Matrix_();
    Spots_();
    View_();
    Fade_();
    Hit_();
    Tablet_();
    Slide_();
    Cfg_();
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("floatscreen: all passed\n");
    return 0;
}
