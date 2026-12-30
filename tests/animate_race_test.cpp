// animate_race_test <animate.dlo> : the built plugin in a stand-in for the game. A real OpenGL window, two bikes with
// a leader light drawn the way the game draws them, the plugin calls it makes. Read in every single frame: the light
// is never lit on a bike that does not lead, not in the first frame of a new race nor at a detail level never drawn before.
#define NOMINMAX
#include <windows.h>
#include <GL/gl.h>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
#include "../src/animate.h"
#include "../src/pluginsdk.h"

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { ++failures; std::printf("FAIL "); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)
template <class F> static F Gl(const char* n) { return reinterpret_cast<F>(wglGetProcAddress(n)); }

constexpr int W = 640, H = 480, TW = 128, TH = 32;
static HMODULE g_dll;
static HDC g_dc;
static GLuint g_fbo;
static void(APIENTRY* g_bindFbo)(GLenum, GLuint);
template <class F, class... A> static void Call(const char* n, A... a) {
    if (F* f = reinterpret_cast<F*>(GetProcAddress(g_dll, n))) f(a...);
}

// The band's picture: dark stripes of its own, so it has a print; nothing on it is green.
static std::vector<uint8_t> Band() {
    std::vector<uint8_t> px(TW * TH * 4);
    for (int y = 0; y < TH; ++y)
        for (int x = 0; x < TW; ++x) {
            const uint8_t v = uint8_t(20 + (x * 7 + y * 5) % 60 + (y > TH / 2 ? 50 : 0) + (x > TW / 3 ? 30 : 0));
            uint8_t* p = &px[size_t(y * TW + x) * 4];
            p[0] = v, p[1] = uint8_t(v / 2), p[2] = uint8_t(v / 3), p[3] = 255;
        }
    return px;
}
static GLuint Upload() {
    GLuint id;
    glGenTextures(1, &id), glBindTexture(GL_TEXTURE_2D, id);
    std::vector<uint8_t> px = Band(), half;
    int w = TW, h = TH, ow, oh;
    for (int level = 0;; ++level) {
        glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        if (w == 1 && h == 1) break;
        laptimer::Half(px, w, h, half, ow, oh), px.swap(half), w = ow, h = oh;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    return id;
}

// A box 12 cm wide round the bike's origin, each side cut in `cuts` strips: another detail level, another index count.
struct Mesh { std::vector<float> v; std::vector<uint16_t> i; };
static Mesh Box(int cuts) {
    Mesh m;
    for (int side = 0; side < 4; ++side)
        for (int k = 0; k < cuts; ++k) {
            const uint16_t at = uint16_t(m.v.size() / 8);
            for (const int c : {0, 1, 2, 3}) {
                const float s = float(k + (c == 1 || c == 2)) / cuts, t = c > 1 ? 1.0f : 0.0f, a = s * 2 - 1;
                const float nx = side == 0 ? 1.0f : side == 1 ? -1.0f : 0, nz = side == 2 ? 1.0f : side == 3 ? -1.0f : 0;
                for (const float f : {0.06f * (nx + (nx == 0 ? a : 0)), 0.04f * (t * 2 - 1), 0.06f * (nz + (nz == 0 ? a : 0)), nx, 0.0f, nz, s, t}) m.v.push_back(f);
            }
            for (const int q : {0, 1, 2, 0, 2, 3}) m.i.push_back(uint16_t(at + q));
        }
    return m;
}

struct Rider { int num; float x, y, z; const char* name; };
static const Rider kRiders[2] = {{7, 100, 5, 200, "Us"}, {41, 100.7f, 5, 201.6f, "Them"}};
static bool g_drawn = true;
static GLuint g_tex[2];
static Mesh g_mesh;

static void Enter(int session) {
    sdk_mxb::SPluginsBikeEvent_t e{};
    strcpy_s(e.m_szRiderName, "Us"), strcpy_s(e.m_szBikeID, "test_bike"), strcpy_s(e.m_szTrackID, "test_track");
    e.m_iLimiter = 13000;
    Call<void(void*, int)>("EventInit", (void*)&e, int(sizeof e));
    for (const Rider& r : kRiders) {
        sdk::RaceAddEntry a{};
        a.m_iRaceNum = r.num, strcpy_s(a.m_szName, r.name);
        Call<void(void*, int)>("RaceAddEntry", (void*)&a, int(sizeof a));
    }
    int32_t s[6] = {session, 16, 0, 0, 0, 0};
    Call<void(void*, int)>("RaceSession", (void*)s, int(sizeof s)), Call<void(void*, int)>("RunInit", (void*)s, int(sizeof s)), Call<void()>("RunStart");
}
static void Order(int session, int first, int second) {
    sdk_mxb::SPluginsRaceClassification_t h{};
    h.m_iSession = session, h.m_iNumEntries = 2;
    sdk_mxb::SPluginsRaceClassificationEntry_t e[2]{};
    e[0].m_iRaceNum = first, e[1].m_iRaceNum = second, e[1].m_iGap = 900;
    Call<void(void*, int, void*, int)>("RaceClassification", (void*)&h, int(sizeof h), (void*)e, int(sizeof e[0]));
}

/// One frame of the game; how many green pixels each bike's light shows.
struct Seen { int us = 0, them = 0; };
static Seen Frame() {
    sdk_mxb::SPluginsRaceTrackPosition_t t[2]{};
    for (int i = 0; i < 2; ++i) t[i].m_iRaceNum = kRiders[i].num, t[i].m_fPosX = kRiders[i].x, t[i].m_fPosY = kRiders[i].y, t[i].m_fPosZ = kRiders[i].z;
    Call<void(int, void*, int)>("RaceTrackPosition", 2, (void*)t, int(sizeof t[0]));
    float d[60] = {};   // facing +z
    ((int*)d)[0] = 9000, ((int*)d)[3] = 3, d[6] = kRiders[0].x, d[7] = kRiders[0].y, d[8] = kRiders[0].z, d[15] = d[19] = d[23] = 1;
    Call<void(void*, int, float, float)>("RunTelemetry", (void*)d, int(sizeof d), float(GetTickCount64() % 100000) / 1000, 0.1f);
    g_bindFbo(0x8D40, g_fbo);
    glViewport(0, 0, W, H), glClearColor(.3f, .2f, .2f, 1), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST), glDepthFunc(GL_LEQUAL), glEnable(GL_TEXTURE_2D), glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (const GLenum a : {GL_VERTEX_ARRAY, GL_NORMAL_ARRAY, GL_TEXTURE_COORD_ARRAY}) glEnableClientState(a);
    const float k = 1.5f, n = .05f, fa = 600;   // the game's eye space looks down +z, and its projection flips it back
    float pr[16] = {};
    pr[0] = k * H / W, pr[5] = k, pr[10] = (fa + n) / (fa - n), pr[11] = 1, pr[14] = -2 * fa * n / (fa - n);
    glMatrixMode(GL_PROJECTION), glLoadMatrixf(pr), glMatrixMode(GL_MODELVIEW);
    const float c = std::cos(.5f), s = std::sin(.5f);   // the view tilted down 29 degrees, from over our own fork
    Seen out;
    int cx[2], cy[2];
    for (int i = 0; i < 2; ++i) {
        const float x = kRiders[i].x - kRiders[0].x, y = kRiders[i].y - (kRiders[0].y + .45f), z = kRiders[i].z - (kRiders[0].z - .35f);
        const float ey = y * c + z * s, ez = -y * s + z * c;
        const float mv[16] = {1, 0, 0, 0, 0, c, -s, 0, 0, s, c, 0, x, ey, ez, 1};
        cx[i] = int(W / 2 + x / ez * k * H / 2), cy[i] = int(H / 2 + ey / ez * k * H / 2);
        if (!g_drawn) continue;
        glLoadMatrixf(mv);
        glBindTexture(GL_TEXTURE_2D, g_tex[i]);
        glVertexPointer(3, GL_FLOAT, 32, g_mesh.v.data()), glNormalPointer(GL_FLOAT, 32, g_mesh.v.data() + 3), glTexCoordPointer(2, GL_FLOAT, 32, g_mesh.v.data() + 6);
        glDrawElements(GL_TRIANGLES, GLsizei(g_mesh.i.size()), GL_UNSIGNED_SHORT, g_mesh.i.data());
    }
    static std::vector<uint8_t> px(size_t(W) * H * 4);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    for (int i = 0; i < 2; ++i)
        for (int y = (std::max)(0, cy[i] - 60); y < (std::min)(H, cy[i] + 60); ++y)
            for (int x = (std::max)(0, cx[i] - 60); x < (std::min)(W, cx[i] + 60); ++x) {
                const uint8_t* p = &px[size_t(y * W + x) * 4];
                (i ? out.them : out.us) += p[1] > 150 && p[1] > p[0] + 60;
            }
    g_bindFbo(0x8D40, 0);
    reinterpret_cast<BOOL(WINAPI*)(HDC)>(GetProcAddress(GetModuleHandleA("opengl32.dll"), "wglSwapBuffers"))(g_dc);
    Sleep(5);
    return out;
}
/// `frames` frames with #41 leading: ours never lit; how many ms until theirs is, -1 never.
static int Race(const char* what, int frames) {
    int own = 0, lit = -1, gone = 0;
    const uint64_t from = GetTickCount64();
    for (int i = 0; i < frames; ++i) {
        const Seen s = Frame();
        own += s.us > 8;
        if (s.them > 20 && lit < 0) lit = int(GetTickCount64() - from);
        else if (s.them <= 20 && lit >= 0) ++gone;
    }
    std::printf("%s: ours lit in %d of %d frames, the leader's lit after %d ms\n", what, own, frames, lit);
    CHECK(own == 0, "%s: our light is lit in %d frames while #41 leads", what, own);
    CHECK(lit >= 0 && gone == 0, "%s: the leader's light comes on and stays on (%d ms, out in %d frames)", what, lit, gone);
    return lit;
}

int main(int argc, char** argv) {
    if (argc < 2) return std::printf("animate_race_test <animate.dlo>\n"), 2;
    WNDCLASSA wc{};
    wc.lpfnWndProc = DefWindowProcA, wc.hInstance = GetModuleHandleA(nullptr), wc.lpszClassName = "animate_race_test", wc.style = CS_OWNDC;
    RegisterClassA(&wc);
    HWND wnd = CreateWindowA(wc.lpszClassName, "", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);   // never shown
    g_dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pf{sizeof pf, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    pf.cDepthBits = 24;
    SetPixelFormat(g_dc, ChoosePixelFormat(g_dc, &pf), &pf);
    HGLRC rc = wglCreateContext(g_dc);
    if (!rc || !wglMakeCurrent(g_dc, rc)) { std::printf("animate_race: skipped, no OpenGL\n"); return 0; }
    g_bindFbo = Gl<void(APIENTRY*)(GLenum, GLuint)>("glBindFramebuffer");
    const auto genFbo = Gl<void(APIENTRY*)(GLsizei, GLuint*)>("glGenFramebuffers");
    const auto toTex = Gl<void(APIENTRY*)(GLenum, GLenum, GLenum, GLuint, GLint)>("glFramebufferTexture2D");
    if (!g_bindFbo || !genFbo || !toTex || !wglGetProcAddress("glCreateShader")) { std::printf("animate_race: skipped, no OpenGL 2 with framebuffers\n"); return 0; }
    GLuint target[2];
    glGenTextures(2, target);
    for (int i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, target[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, i ? 0x81A6 : GL_RGBA8, W, H, 0, i ? GL_DEPTH_COMPONENT : GL_RGBA, i ? GL_UNSIGNED_INT : GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    }
    genFbo(1, &g_fbo), g_bindFbo(0x8D40, g_fbo);
    toTex(0x8D40, 0x8CE0, GL_TEXTURE_2D, target[0], 0), toTex(0x8D40, 0x8D00, GL_TEXTURE_2D, target[1], 0);

    // the plugin in a folder of its own, its animate.ini beside it
    char dir[MAX_PATH];
    GetTempPathA(MAX_PATH, dir);
    const std::string play = std::string(dir) + "animate_race_test_" + std::to_string(GetCurrentProcessId());
    CreateDirectoryA(play.c_str(), nullptr);
    std::vector<uint8_t> band = Band();
    std::ofstream(play + "\\animate.ini") << "[plugin]\nupdate = off\n[leader light]\ntexture = band\nshow = leader\nglow = on\nprint = "
                                          << animate::PrintText(animate::MakePrint(band.data(), TW, TH, 4, TW * 4, false, false)) << "\n";
    CopyFileA(argv[1], (play + "\\animate.dlo").c_str(), FALSE);
    g_dll = LoadLibraryA((play + "\\animate.dlo").c_str());
    CHECK(g_dll != nullptr, "%s loads (%lu)", argv[1], GetLastError());
    if (g_dll) {
        char save[] = "C:\\none\\";
        Call<int(char*)>("Startup", save);
        g_mesh = Box(3), g_tex[0] = Upload(), g_tex[1] = Upload();
        Enter(6), Order(6, 41, 7);
        Race("the first race", 200);
        // a new race: the bikes loaded again, the same ids free for them
        for (int round = 0; round < 6; ++round) {
            glDeleteTextures(2, g_tex);
            Call<void()>("RunDeinit"), Call<void()>("EventDeinit"), Call<void()>("RaceDeinit");
            for (int i = 0; i < 37 * round; ++i) g_drawn = false, Frame();   // at any point between two surveys
            g_tex[0] = Upload(), g_tex[1] = Upload();
            Enter(6), Order(6, 41, 7);
            if (round % 2) for (int i = 0; i < 60; ++i) Frame();   // loaded, not drawn yet
            g_drawn = true;
            CHECK(Race(round % 2 ? "a new race, drawn a while after it loaded" : "a new race", 120) < 200, "known from the first frames");
        }
        for (const int cuts : {5, 2, 8}) { g_mesh = Box(cuts); CHECK(Race("a detail level never drawn before", 160) < 700, "known within half a second"); }
        for (const int cuts : {3, 5, 2}) { g_mesh = Box(cuts); CHECK(Race("a detail level drawn before", 60) < 100, "known at once"); }
        Order(6, 7, 41);
        int us = 0, them = 0;
        for (int i = 0; i < 60; ++i) { const Seen s = Frame(); if (i > 3) us += s.us > 20, them += s.them > 8; }
        CHECK(us == 56 && them == 0, "we lead: ours lit in %d of 56 frames, theirs in %d", us, them);
    }
    std::printf(failures ? "animate_race: %d failed\n" : "animate_race: all passed\n", failures);
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), failures ? 1u : 0u);   // the plugin's hooks and threads stay in
}
