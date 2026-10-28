// supersample - research proof of concept for a higher-than-screen "photo" in MX Bikes.
//
//   supersample <mesh dir from edf_dump.py> <out dir>
//
// Renders one real bike (the main object of a .edf, dumped by edf_dump.py) the way the game
// draws its world pass: a legacy GL context, glFrustum on GL_PROJECTION, fixed-function
// lighting, mipmapped textures. Then it takes the same frame three ways:
//
//   1x       1920x1080 into an FBO (a normal screen-sized shot)
//   big      the whole frame in one large FBO (3840x2160 and 7680x4320); what the game's own
//            F10 high-resolution screenshot does
//   tiled    2x2 tiles of 1920x1080, each with an off-centre glFrustum, stitched to 3840x2160;
//            compared pixel by pixel against big to show the two methods are equivalent
//
// Each is written as a binary PPM; the python side turns them into PNG/JPG and the
// side-by-side sheet. The window is created hidden and never shown.
//
// Build (x64 VS dev prompt): cl /O2 /EHsc supersample.cpp opengl32.lib gdi32.lib user32.lib
#include <windows.h>
#include <GL/gl.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define GLF(ret, name, args) typedef ret(APIENTRY* PFN_##name) args; static PFN_##name name = nullptr;
GLF(void, glGenFramebuffersEXT, (GLsizei, GLuint*))
GLF(void, glDeleteFramebuffersEXT, (GLsizei, const GLuint*))
GLF(void, glBindFramebufferEXT, (GLenum, GLuint))
GLF(void, glGenRenderbuffersEXT, (GLsizei, GLuint*))
GLF(void, glDeleteRenderbuffersEXT, (GLsizei, const GLuint*))
GLF(void, glBindRenderbufferEXT, (GLenum, GLuint))
GLF(void, glRenderbufferStorageEXT, (GLenum, GLenum, GLsizei, GLsizei))
GLF(void, glRenderbufferStorageMultisampleEXT, (GLenum, GLsizei, GLenum, GLsizei, GLsizei))
GLF(void, glFramebufferRenderbufferEXT, (GLenum, GLenum, GLenum, GLuint))
GLF(GLenum, glCheckFramebufferStatusEXT, (GLenum))
GLF(void, glBlitFramebufferEXT, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))

constexpr GLenum FB = 0x8D40, RB = 0x8D41, READ_FB = 0x8CA8, DRAW_FB = 0x8CA9;
constexpr GLenum COLOR0 = 0x8CE0, DEPTH_ATT = 0x8D00, DEPTH24 = 0x81A6, COMPLETE = 0x8CD5;

static bool LoadGl() {
#define L(n) n = (PFN_##n)wglGetProcAddress(#n); if (!n) { std::printf("missing %s\n", #n); return false; }
    L(glGenFramebuffersEXT) L(glDeleteFramebuffersEXT) L(glBindFramebufferEXT) L(glGenRenderbuffersEXT)
    L(glDeleteRenderbuffersEXT) L(glBindRenderbufferEXT) L(glRenderbufferStorageEXT)
    L(glRenderbufferStorageMultisampleEXT) L(glFramebufferRenderbufferEXT) L(glCheckFramebufferStatusEXT)
    L(glBlitFramebufferEXT)
#undef L
    return true;
}

// ---- the mesh --------------------------------------------------------------------------------
struct Batch { uint32_t t0, tn; int32_t tex; };
static std::vector<float> g_v;
static std::vector<uint32_t> g_t;
static std::vector<Batch> g_b;
static std::vector<GLuint> g_tex;

static bool ReadAll(const std::string& p, std::vector<uint8_t>& d) {
    FILE* f = nullptr;
    if (fopen_s(&f, p.c_str(), "rb") || !f) return false;
    _fseeki64(f, 0, SEEK_END); d.resize((size_t)_ftelli64(f)); _fseeki64(f, 0, SEEK_SET);
    const bool ok = fread(d.data(), 1, d.size(), f) == d.size();
    fclose(f);
    return ok;
}

static bool LoadMesh(const std::string& dir) {
    std::vector<uint8_t> d;
    if (!ReadAll(dir + "/mesh.bin", d) || d.size() < 12) return false;
    uint32_t nv, nt, nb;
    memcpy(&nv, &d[0], 4); memcpy(&nt, &d[4], 4); memcpy(&nb, &d[8], 4);
    size_t o = 12;
    g_v.resize(size_t(nv) * 8); memcpy(g_v.data(), &d[o], g_v.size() * 4); o += g_v.size() * 4;
    g_t.resize(size_t(nt) * 3); memcpy(g_t.data(), &d[o], g_t.size() * 4); o += g_t.size() * 4;
    g_b.resize(nb); memcpy(g_b.data(), &d[o], nb * sizeof(Batch));
    int maxTex = -1;
    for (auto& b : g_b) maxTex = b.tex > maxTex ? b.tex : maxTex;
    for (int i = 0; i <= maxTex; ++i) {
        std::vector<uint8_t> t;
        GLuint id = 0;
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glTexParameteri(GL_TEXTURE_2D, 0x8191 /* GL_GENERATE_MIPMAP */, GL_TRUE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameterf(GL_TEXTURE_2D, 0x84FE /* MAX_ANISOTROPY */, 8.0f);
        if (ReadAll(dir + "/tex" + std::to_string(i) + ".rgba", t) && t.size() > 8) {
            uint32_t w, h; memcpy(&w, &t[0], 4); memcpy(&h, &t[4], 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, &t[8]);
        }
        g_tex.push_back(id);
    }
    std::printf("mesh: %u verts, %u tris, %u batches, %zu textures\n", nv, nt, nb, g_tex.size());
    return true;
}

// ---- the camera, the way the game sets it up ------------------------------------------------
// Full frustum at the near plane: 16:9, vertical fov ~30 degrees.
constexpr double kNear = 0.05, kFar = 100.0;
constexpr double kTop = kNear * 0.2679;   // tan(15 deg)
constexpr double kRight = kTop * 16.0 / 9.0;

static void LookAt(const float e[3], const float c[3]) {
    float f[3] = {c[0] - e[0], c[1] - e[1], c[2] - e[2]};
    float l = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]); for (float& x : f) x /= l;
    float up[3] = {0, 1, 0};
    float s[3] = {f[1] * up[2] - f[2] * up[1], f[2] * up[0] - f[0] * up[2], f[0] * up[1] - f[1] * up[0]};
    l = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]); for (float& x : s) x /= l;
    float u[3] = {s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0]};
    const float m[16] = {s[0], u[0], -f[0], 0, s[1], u[1], -f[1], 0, s[2], u[2], -f[2], 0, 0, 0, 0, 1};
    glMultMatrixf(m);
    glTranslatef(-e[0], -e[1], -e[2]);
}

// Draws the frame into whatever is bound, with the sub-rectangle [x0,x1]x[y0,y1] (0..1 of the
// full image) of the full frustum. (0,1,0,1) is the whole frame.
static void DrawFrame(int w, int h, double x0, double x1, double y0, double y1) {
    glViewport(0, 0, w, h);
    glClearColor(0.62f, 0.70f, 0.80f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    const double l = -kRight + 2 * kRight * x0, r = -kRight + 2 * kRight * x1;
    const double b = -kTop + 2 * kTop * y0, t = -kTop + 2 * kTop * y1;
    glFrustum(l, r, b, t, kNear, kFar);
    const float eye[3] = {1.45f, 1.30f, 1.05f}, at[3] = {0.0f, 0.70f, -0.25f};
    LookAt(eye, at);   // the camera multiplied into GL_PROJECTION, as the game does
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glScalef(-1, 1, 1);   // .edf is left-handed: without this the decals read mirrored

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_NORMALIZE);
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, GL_TRUE);
    const float dir[4] = {0.45f, 0.8f, 0.4f, 0}, amb[4] = {0.38f, 0.38f, 0.42f, 1}, dif[4] = {0.85f, 0.83f, 0.78f, 1};
    glLightfv(GL_LIGHT0, GL_POSITION, dir); glLightfv(GL_LIGHT0, GL_AMBIENT, amb); glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    const float mat[4] = {1, 1, 1, 1}, spec[4] = {0.25f, 0.25f, 0.25f, 1};
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, mat);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, spec); glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 24);
    glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, 0.5f);

    glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_NORMAL_ARRAY); glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(3, GL_FLOAT, 32, &g_v[0]);
    glNormalPointer(GL_FLOAT, 32, &g_v[3]);
    glTexCoordPointer(2, GL_FLOAT, 32, &g_v[6]);
    for (const Batch& bt : g_b) {
        if (bt.tex >= 0) { glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, g_tex[bt.tex]); }
        else glDisable(GL_TEXTURE_2D);
        glDrawElements(GL_TRIANGLES, bt.tn * 3, GL_UNSIGNED_INT, &g_t[size_t(bt.t0) * 3]);
    }
    glDisableClientState(GL_VERTEX_ARRAY); glDisableClientState(GL_NORMAL_ARRAY); glDisableClientState(GL_TEXTURE_COORD_ARRAY);
}

// ---- a render target -------------------------------------------------------------------------
struct Target {
    GLuint fb = 0, col = 0, dep = 0;   // the (maybe multisampled) one we draw into
    GLuint rfb = 0, rcol = 0;          // single-sample resolve target when samples > 0
    int w = 0, h = 0, samples = 0;
    bool Make(int W, int H, int S) {
        w = W; h = H; samples = S;
        glGenFramebuffersEXT(1, &fb); glBindFramebufferEXT(FB, fb);
        glGenRenderbuffersEXT(1, &col); glBindRenderbufferEXT(RB, col);
        if (S) glRenderbufferStorageMultisampleEXT(RB, S, GL_RGBA8, W, H); else glRenderbufferStorageEXT(RB, GL_RGBA8, W, H);
        glFramebufferRenderbufferEXT(FB, COLOR0, RB, col);
        glGenRenderbuffersEXT(1, &dep); glBindRenderbufferEXT(RB, dep);
        if (S) glRenderbufferStorageMultisampleEXT(RB, S, DEPTH24, W, H); else glRenderbufferStorageEXT(RB, DEPTH24, W, H);
        glFramebufferRenderbufferEXT(FB, DEPTH_ATT, RB, dep);
        if (glCheckFramebufferStatusEXT(FB) != COMPLETE) return false;
        if (S) {
            glGenFramebuffersEXT(1, &rfb); glBindFramebufferEXT(FB, rfb);
            glGenRenderbuffersEXT(1, &rcol); glBindRenderbufferEXT(RB, rcol);
            glRenderbufferStorageEXT(RB, GL_RGBA8, W, H);
            glFramebufferRenderbufferEXT(FB, COLOR0, RB, rcol);
            if (glCheckFramebufferStatusEXT(FB) != COMPLETE) return false;
        }
        glBindFramebufferEXT(FB, fb);
        return true;
    }
    void Read(std::vector<uint8_t>& rgb) {
        if (samples) {
            glBindFramebufferEXT(READ_FB, fb); glBindFramebufferEXT(DRAW_FB, rfb);
            glBlitFramebufferEXT(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebufferEXT(FB, rfb);
        }
        rgb.resize(size_t(w) * h * 3);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
        glBindFramebufferEXT(FB, fb);
    }
    void Free() {
        glBindFramebufferEXT(FB, 0);
        GLuint f[2] = {fb, rfb}, r[3] = {col, dep, rcol};
        glDeleteFramebuffersEXT(2, f); glDeleteRenderbuffersEXT(3, r);
    }
};

// Bottom-up GL rows -> top-down PPM.
static bool WritePpm(const std::string& p, int w, int h, const std::vector<uint8_t>& rgb) {
    FILE* f = nullptr;
    if (fopen_s(&f, p.c_str(), "wb") || !f) return false;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; --y) fwrite(&rgb[size_t(y) * w * 3], 1, size_t(w) * 3, f);
    fclose(f);
    return true;
}

static double Ms(std::chrono::steady_clock::time_point a) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
}

// One whole frame at W x H in one FBO.
static bool Big(const std::string& out, const char* name, int W, int H, int S, std::vector<uint8_t>& rgb) {
    auto t0 = std::chrono::steady_clock::now();
    Target t;
    if (!t.Make(W, H, S)) { std::printf("%s: FBO %dx%d x%d INCOMPLETE\n", name, W, H, S); t.Free(); return false; }
    DrawFrame(W, H, 0, 1, 0, 1);
    t.Read(rgb);
    t.Free();
    const double ms = Ms(t0);
    const bool ok = WritePpm(out + "/" + name + ".ppm", W, H, rgb);
    std::printf("%s: %dx%d msaa %d, %.0f ms (render + readback) %s\n", name, W, H, S, ms, ok ? "ok" : "WRITE FAILED");
    return ok;
}

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: supersample <mesh dir> <out dir>\n"); return 2; }
    const std::string dir = argv[1], out = argv[2];
    WNDCLASSA wc = {}; wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "supersample";
    RegisterClassA(&wc);
    HWND w = CreateWindowExA(0, "supersample", "supersample", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    HDC dc = GetDC(w);
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    pfd.cDepthBits = 24;
    SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
    HGLRC rc = wglCreateContext(dc);
    wglMakeCurrent(dc, rc);
    if (!LoadGl()) return 1;
    GLint maxRb = 0, maxSamples = 0;
    glGetIntegerv(0x84E8 /* MAX_RENDERBUFFER_SIZE */, &maxRb);
    glGetIntegerv(0x8D57 /* MAX_SAMPLES */, &maxSamples);
    std::printf("GL %s | %s | max renderbuffer %d, max samples %d\n", (const char*)glGetString(GL_VERSION),
                (const char*)glGetString(GL_RENDERER), maxRb, maxSamples);
    if (!LoadMesh(dir)) { std::printf("no mesh in %s\n", dir.c_str()); return 1; }

    std::vector<uint8_t> a, big4k, tiled;
    // The shots a player compares: the screen-sized one and the big ones, all with 4x MSAA like
    // core.ini [hrs] multisample=4.
    Big(out, "shot_1x_1080p", 1920, 1080, 4, a);
    Big(out, "shot_4x_2160p", 3840, 2160, 4, a);
    Big(out, "shot_16x_4320p", 7680, 4320, 4, a);

    // Equivalence: one big FBO vs 2x2 off-centre tiles, no MSAA (so the comparison is exact).
    Big(out, "big_2160p_noaa", 3840, 2160, 0, big4k);
    {
        auto t0 = std::chrono::steady_clock::now();
        const int TW = 1920, TH = 1080, N = 2, W = TW * N, H = TH * N;
        tiled.assign(size_t(W) * H * 3, 0);
        Target t;
        if (!t.Make(TW, TH, 0)) { std::printf("tile FBO incomplete\n"); return 1; }
        std::vector<uint8_t> tile;
        for (int ty = 0; ty < N; ++ty)
            for (int tx = 0; tx < N; ++tx) {
                DrawFrame(TW, TH, double(tx) / N, double(tx + 1) / N, double(ty) / N, double(ty + 1) / N);
                t.Read(tile);
                for (int y = 0; y < TH; ++y)
                    memcpy(&tiled[(size_t(ty * TH + y) * W + tx * TW) * 3], &tile[size_t(y) * TW * 3], size_t(TW) * 3);
            }
        t.Free();
        const double ms = Ms(t0);
        WritePpm(out + "/tiled_2160p_noaa.ppm", W, H, tiled);
        size_t diff = 0, maxd = 0;
        for (size_t i = 0; i < tiled.size(); ++i) {
            const size_t d = size_t(std::abs(int(tiled[i]) - int(big4k[i])));
            if (d) ++diff;
            if (d > maxd) maxd = d;
        }
        std::printf("tiled_2160p_noaa: 2x2 tiles of %dx%d, %.0f ms; vs big: %zu of %zu channels differ, max %zu\n",
                    TW, TH, ms, diff, tiled.size(), maxd);
    }
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(rc);
    ReleaseDC(w, dc);
    DestroyWindow(w);
    return 0;
}
