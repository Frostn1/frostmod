// src/floatscreen.h: where the floating screen sits and faces, and its settings lines.
#include "../src/floatscreen.h"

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
    const Place* s = Spots(&n);
    CHECK(n == 3, "three quick spots");
    const float eyes[2][2] = {{0.38f, 0.27f}, {0.23f, 0.275f}};
    for (int i = 0; i < n; ++i) {
        float m[16];
        ModelMatrix(s[i], 0, 0, 0, m);
        for (const auto& eye : eyes) {
            const float e[3] = {-m[12], eye[0] - m[13], eye[1] - m[14]};
            const float len = std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
            const float c = (m[8] * e[0] + m[9] * e[1] + m[10] * e[2]) / len;
            CHECK(c > std::cos(20 * 0.017453293f), "%s: %.0f degrees off the eye %.2f m up", SpotName(i),
                  std::acos(c) * 57.29578f, eye[0]);
            for (const float su : {-0.5f, 0.5f})
                for (const float sv : {-0.25f, 0.25f}) {
                    const float w = s[i].width;
                    const float x = m[12] + (su * m[0] + sv * m[4]) * w, z = m[14] + (su * m[2] + sv * m[6]) * w;
                    const float side = std::atan2(std::fabs(x), eye[1] - z) * 57.29578f;
                    CHECK(side < 40, "%s: a corner %.0f degrees to the side", SpotName(i), side);
                }
        }
        if (s[i].right != 0) CHECK((s[i].right < 0) == (m[8] < 0), "%s turns toward the middle", SpotName(i));
    }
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
}

int main() {
    Matrix_();
    Spots_();
    Cfg_();
    if (g_failures) { std::printf("%d failure(s)\n", g_failures); return 1; }
    std::printf("floatscreen: all passed\n");
    return 0;
}
