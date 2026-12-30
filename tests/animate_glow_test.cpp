// The leader light's glow on the graphics card, with the plugin's own shader: a strip round a fork leg, a fender
// in front of half of it. The glow lies round the strip and on the leg, never on the fender. Skipped where there
// is no OpenGL 2 with framebuffers.
#define NOMINMAX
#include <windows.h>
#include <GL/gl.h>
#include <cmath>
#include <cstdio>
#include <vector>
#include "../src/animate.h"

template <class F> static F Get(const char* n) { return reinterpret_cast<F>(wglGetProcAddress(n)); }
static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { ++failures; std::printf("FAIL "); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

constexpr int W = 400, H = 300;
// A tube along y from y0 to y1, facing out.
static void Tube(float r, float y0, float y1) {
    glBegin(GL_QUAD_STRIP);
    for (int k = 0; k <= 64; ++k) {
        const float a = k * 6.2831853f / 64, x = std::cos(a), z = std::sin(a);
        glNormal3f(x, 0, z), glTexCoord2f(0, 0), glVertex3f(r * x, y1, r * z), glVertex3f(r * x, y0, r * z);
    }
    glEnd();
}
// The strip's top and bottom rims face up and down: that is what lays the glow on the leg.
static void Strip() {
    const float r = 0.0315f, in = 0.0291f, h = 0.0075f;
    Tube(r, -h, h);
    for (const float s : {-1.0f, 1.0f}) {
        glBegin(GL_QUAD_STRIP);
        for (int k = 0; k <= 64; ++k) {
            const float a = k * 6.2831853f / 64, x = std::cos(a), z = std::sin(a);
            glNormal3f(0, s, 0), glVertex3f(in * x, s * h, in * z), glVertex3f(r * x, s * h, r * z);
        }
        glEnd();
    }
}

int main() {
    WNDCLASSA wc{};
    wc.lpfnWndProc = DefWindowProcA, wc.hInstance = GetModuleHandleA(nullptr), wc.lpszClassName = "animate_glow_test";
    RegisterClassA(&wc);
    HWND wnd = CreateWindowA(wc.lpszClassName, "", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);   // never shown
    HDC dc = GetDC(wnd);
    PIXELFORMATDESCRIPTOR pf{sizeof pf, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL, PFD_TYPE_RGBA, 32};
    pf.cDepthBits = 24;
    SetPixelFormat(dc, ChoosePixelFormat(dc, &pf), &pf);
    HGLRC rc = wglCreateContext(dc);
    if (!rc || !wglMakeCurrent(dc, rc)) { std::printf("animate_glow: skipped, no OpenGL\n"); return 0; }
    auto createShader = Get<GLuint(APIENTRY*)(GLenum)>("glCreateShader");
    auto source = Get<void(APIENTRY*)(GLuint, GLsizei, const char* const*, const GLint*)>("glShaderSource");
    auto compile = Get<void(APIENTRY*)(GLuint)>("glCompileShader");
    auto createProgram = Get<GLuint(APIENTRY*)()>("glCreateProgram");
    auto attach = Get<void(APIENTRY*)(GLuint, GLuint)>("glAttachShader");
    auto link = Get<void(APIENTRY*)(GLuint)>("glLinkProgram");
    auto use = Get<void(APIENTRY*)(GLuint)>("glUseProgram");
    auto programiv = Get<void(APIENTRY*)(GLuint, GLenum, GLint*)>("glGetProgramiv");
    auto uniform = Get<GLint(APIENTRY*)(GLuint, const char*)>("glGetUniformLocation");
    auto set = Get<void(APIENTRY*)(GLint, GLfloat)>("glUniform1f");
    auto gen = Get<void(APIENTRY*)(GLsizei, GLuint*)>("glGenFramebuffers");
    auto bind = Get<void(APIENTRY*)(GLenum, GLuint)>("glBindFramebuffer");
    auto genRb = Get<void(APIENTRY*)(GLsizei, GLuint*)>("glGenRenderbuffers");
    auto bindRb = Get<void(APIENTRY*)(GLenum, GLuint)>("glBindRenderbuffer");
    auto storage = Get<void(APIENTRY*)(GLenum, GLenum, GLsizei, GLsizei)>("glRenderbufferStorage");
    auto attachRb = Get<void(APIENTRY*)(GLenum, GLenum, GLenum, GLuint)>("glFramebufferRenderbuffer");
    auto status = Get<GLenum(APIENTRY*)(GLenum)>("glCheckFramebufferStatus");
    if (!createShader || !use || !gen || !storage || !status) { std::printf("animate_glow: skipped, OpenGL %s\n", (const char*)glGetString(GL_VERSION)); return 0; }
    GLuint fb = 0, rb[2] = {};
    gen(1, &fb), bind(0x8D40, fb), genRb(2, rb);
    bindRb(0x8D41, rb[0]), storage(0x8D41, GL_RGBA8, W, H), attachRb(0x8D40, 0x8CE0, 0x8D41, rb[0]);
    bindRb(0x8D41, rb[1]), storage(0x8D41, 0x81A6 /*DEPTH24*/, W, H), attachRb(0x8D40, 0x8D00, 0x8D41, rb[1]);
    CHECK(status(0x8D40) == 0x8CD5, "the framebuffer is complete");

    const GLuint v = createShader(0x8B31), f = createShader(0x8B30), prog = createProgram();
    source(v, 1, &animate::kGlowVs, nullptr), compile(v), source(f, 1, &animate::kGlowFs, nullptr), compile(f);
    attach(prog, v), attach(prog, f), link(prog);
    GLint ok = 0;
    programiv(prog, 0x8B82, &ok);
    CHECK(ok, "the glow's shader builds");
    const unsigned char green[4] = {20, 255, 60, 255};
    GLuint tex = 0;
    glGenTextures(1, &tex), glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, green);

    // Green on the fender (the right half), and round the strip on the open side.
    auto shoot = [&](float dist, float pitch, float gap, bool front, long& fender, long& open) {
        glViewport(0, 0, W, H), glClearColor(0, 0, 0, 0), glDepthMask(GL_TRUE), glDepthFunc(GL_LEQUAL), glEnable(GL_DEPTH_TEST), glDisable(GL_BLEND);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        const double n = 0.02, half = n * 0.07 / dist;   // the strip fills the picture alike at every distance
        glMatrixMode(GL_PROJECTION), glLoadIdentity(), glFrustum(-half * W / H, half * W / H, -half, half, n, 100);
        glMatrixMode(GL_MODELVIEW), glLoadIdentity(), glTranslatef(0, 0, -dist), glRotatef(pitch, 1, 0, 0);
        use(0), glDisable(GL_TEXTURE_2D), glColor3f(0, 0, 0);   // black: every green pixel is glow
        Tube(0.029f, -0.2f, 0.2f), Strip();
        const float z = 0.0315f + gap;
        glBegin(GL_QUADS), glVertex3f(0, -0.2f, z), glVertex3f(0.2f, -0.2f, z), glVertex3f(0.2f, 0.2f, z), glVertex3f(0, 0.2f, z), glEnd();
        glEnable(GL_BLEND), glBlendFunc(GL_ONE, GL_ONE), glDepthMask(GL_FALSE);
        use(prog);
        const animate::LeaderGlow g = animate::GlowOfLeader(dist);
        for (int r = 0; r < 4; ++r) {
            set(uniform(prog, "soft"), 2), set(uniform(prog, "gain"), g.gain[r]), set(uniform(prog, "shell"), g.shell[r]);
            set(uniform(prog, "front"), front ? animate::kGlowFront : 0);
            Strip();
        }
        use(0);
        std::vector<unsigned char> px(size_t(W) * H * 4);
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        fender = open = 0;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const int green = px[(size_t(y) * W + x) * 4 + 1];
                if (x > W / 2 + 12) fender += green;
                if (x < W / 2 - 12) open += green;
            }
    };
    for (const float dist : {0.5f, 1.5f, 4.0f, 10.0f})
        for (const float pitch : {-20.0f, 0.0f, 20.0f})
            for (const float gap : {0.006f, 0.012f, 0.02f}) {
                long f0, o0, f1, o1;
                shoot(dist, pitch, gap, false, f0, o0), shoot(dist, pitch, gap, true, f1, o1);
                std::printf("%.1f m, pitch %.0f, fender %.0f mm ahead: on the fender %ld -> %ld, round the strip %ld -> %ld\n", dist, pitch, gap * 1000, f0, f1, o0, o1);
                CHECK(f0 > 0 && f1 * 1000 <= f0, "%.1f m, pitch %.0f: glow on a fender %.0f mm ahead of the strip (%ld)", dist, pitch, gap * 1000, f1);
                CHECK(o1 > 0 && o1 > o0 * 97 / 100 && o1 <= o0 * 101 / 100, "%.1f m, pitch %.0f: the ring looks as before (%ld, was %ld)", dist, pitch, o1, o0);
            }
    CHECK(glGetError() == GL_NO_ERROR, "no GL error");
    wglMakeCurrent(nullptr, nullptr), wglDeleteContext(rc), ReleaseDC(wnd, dc), DestroyWindow(wnd);
    std::printf(failures ? "%d failure(s)\n" : "animate_glow: all passed\n", failures);
    return failures != 0;
}
