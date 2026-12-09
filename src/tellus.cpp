// tellus.dlo - the plugin around tellus.h: copying the game's rut layer into the texture the
// terrain shaders read, and putting the rut lines into those shaders.
//
// The game has built its programs before a plugin loads, so the terrain programs are found on
// the first frame by handle and relinked with the rut lines (shaderswitch.h keeps every uniform
// where the game believes it is). A worker thread reads the layer once a second and re-encodes
// only the 64x64 tiles that moved; the render thread uploads at most kTilesPerFrame of them a
// frame. With FrostMod's shaders=1 A/B in the game too, switching 023/024 drops the rut lines
// until the next game start.
#include <windows.h>
#include <GL/gl.h>
#include <share.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <mutex>
#include <set>
#include <thread>

#include "MinHook.h"
#include "coachterrain.h"
#include "offsets.h"
#include "shaderswitch.h"
#include "tellus.h"
#include "version.h"

namespace tellus {
namespace {

constexpr size_t kOffLayer   = 0x7A8;  // qword: int32 per cell, 16.16 fixed, positive = dug
constexpr size_t kOffVScale  = 0x760;  // float: metres the full uint16 height range spans
constexpr int    kTile       = 64;
constexpr int    kTiles      = (kGrid + kTile - 1) / kTile;
constexpr int    kTilesPerFrame = 64;

std::string g_dir;                     // the plugins folder, trailing backslash
FILE*       g_log = nullptr;
std::mutex  g_logMu;
std::atomic<bool> g_run{false};
std::atomic<int>  g_orient{0};
std::atomic<bool> g_shown{true};       // false: the blank texture instead (Stock, same session)
std::atomic<long long> g_uploadUs{0};  // the longest frame of uploads since the last log line
std::thread       g_worker;
std::vector<uint8_t> g_tex;            // kGrid^2 RGBA, written by the worker, read by uploads
std::mutex        g_mx;
std::vector<int>  g_pending;           // tile indices to upload, under g_mx
std::vector<char> g_queued;            // per tile: already in g_pending, under g_mx
GLuint            g_glTex = 0, g_blank = 0;
float             g_place[4] = {};     // origin x, z and size x, z of the layer in metres, under g_mx

void Log(const char* fmt, ...) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[600];
    const int n = sprintf_s(line, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    va_list a;
    va_start(a, fmt);
    _vsnprintf_s(line + n, sizeof(line) - n, _TRUNCATE, fmt, a);
    va_end(a);
    std::lock_guard<std::mutex> lk(g_logMu);
    if (!g_log) return;
    std::fputs(line, g_log);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

std::string ReadFile(const std::string& path) {
    std::string s;
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) return s;
    char b[4096];
    for (size_t n; (n = std::fread(b, 1, sizeof(b), f)) > 0;) s.append(b, n);
    std::fclose(f);
    return s;
}

bool CopyGuarded(void* dst, const void* src, size_t n) {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The slot whose heightfield is loaded, its layer copied into `out`. False when there is none.
bool ReadLayer(const coachterrain::game::Terrain& t, std::vector<int32_t>& out, coachterrain::Header& hd,
               float& vscale) {
    for (int i = 0; i < mxb::TRACK_SLOT_COUNT; ++i) {
        const uint8_t* slot = coachterrain::game::Slot(t, i);
        coachterrain::Header h;
        h = coachterrain::ReadHeader(slot);
        if (!coachterrain::Plausible(h) || h.cols != kGrid || h.rows != kGrid) continue;
        const int32_t* layer = nullptr;
        if (!CopyGuarded(&layer, slot + kOffLayer, sizeof(layer)) || !layer) continue;
        if (!CopyGuarded(&vscale, slot + kOffVScale, sizeof(vscale)) || !(vscale > 0) || !std::isfinite(vscale)) continue;
        out.resize(size_t(kGrid) * kGrid);
        if (!CopyGuarded(out.data(), layer, out.size() * sizeof(int32_t))) return false;
        hd = h;
        return true;
    }
    return false;
}

void Work() {
    coachterrain::game::Terrain t;
    std::string why;
    if (!coachterrain::game::Locate(t, why)) {
        Log("off: %s", why.c_str());
        return;
    }
    std::vector<int32_t> cur, prev;
    std::vector<char>    redo(size_t(kTiles) * kTiles);
    coachterrain::Header hd, seen;
    int orient = -1;
    auto told = std::chrono::steady_clock::time_point{};
    while (g_run.load()) {
        float vscale = 0;
        const auto t0 = std::chrono::steady_clock::now();
        if (ReadLayer(t, cur, hd, vscale)) {
            const int o = g_orient.load();
            const bool all = prev.size() != cur.size() || o != orient || hd != seen;
            orient = o, seen = hd;
            {
                std::lock_guard<std::mutex> lk(g_mx);
                g_place[0] = hd.origin_x, g_place[1] = hd.origin_z, g_place[2] = hd.size_x, g_place[3] = hd.size_z;
            }
            const float m = vscale / (65535.0f * 65536.0f);
            const float dx = hd.size_x / float(kGrid - 1), dz = hd.size_z / float(kGrid - 1);
            // The texel tiles to redo: those over a cell tile that moved, grown by a cell (a cell's
            // encoding reads its neighbours), or all of them.
            std::fill(redo.begin(), redo.end(), char(all));
            for (int ty = 0; ty < kTiles && !all; ++ty)
                for (int tx = 0; tx < kTiles; ++tx) {
                    const int c0 = tx * kTile, r0 = ty * kTile;
                    const int c1 = (std::min)(c0 + kTile, kGrid) - 1, r1 = (std::min)(r0 + kTile, kGrid) - 1;
                    bool moved = false;
                    for (int r = r0; r <= r1 && !moved; ++r)
                        moved = std::memcmp(&cur[size_t(r) * kGrid + c0], &prev[size_t(r) * kGrid + c0],
                                            size_t(c1 - c0 + 1) * sizeof(int32_t)) != 0;
                    if (!moved) continue;
                    int ax, ay, bx, by;
                    TexelFor(o, (std::max)(c0 - 1, 0), (std::max)(r0 - 1, 0), kGrid, ax, ay);
                    TexelFor(o, (std::min)(c1 + 1, kGrid - 1), (std::min)(r1 + 1, kGrid - 1), kGrid, bx, by);
                    for (int y = (std::min)(ay, by) / kTile; y <= (std::max)(ay, by) / kTile; ++y)
                        for (int x = (std::min)(ax, bx) / kTile; x <= (std::max)(ax, bx) / kTile; ++x) redo[y * kTiles + x] = 1;
                }
            int tiles = 0, nz = 0;
            float deepest = 0;
            for (int id = 0; id < kTiles * kTiles; ++id) {
                if (!redo[id]) continue;
                const int x0 = (id % kTiles) * kTile, y0 = (id / kTiles) * kTile;
                const int x1 = (std::min)(x0 + kTile, kGrid), y1 = (std::min)(y0 + kTile, kGrid);
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x) {
                        int c, r;
                        CellFor(o, x, y, kGrid, c, r);
                        EncodeCell(cur.data(), kGrid, kGrid, c, r, m, dx, dz, &g_tex[(size_t(y) * kGrid + x) * 4]);
                    }
                ++tiles;
                std::lock_guard<std::mutex> lk(g_mx);
                if (!g_queued[id]) g_queued[id] = 1, g_pending.push_back(id);
            }
            if (tiles && t0 - told >= std::chrono::seconds(30)) {
                for (int32_t v : cur) if (v) ++nz, deepest = (std::max)(deepest, float(v) * m);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                Log("layer %dx%d, %.1fx%.1f m at (%.1f, %.1f), vscale %.2f: %d cells dug, deepest %.3f m; "
                    "%d tile(s) redone in %.1f ms (orient %d); uploads %.2f ms a frame at most",
                    hd.cols, hd.rows, hd.size_x, hd.size_z, hd.origin_x, hd.origin_z, vscale, nz, deepest, tiles, ms, o,
                    g_uploadUs.exchange(0) / 1000.0);
                told = t0;
            }
            prev.swap(cur);
        }
        for (int i = 0; i < 10 && g_run.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// Render thread, context current: the texture made (all zeros: worn nowhere, so the shader
// leaves every pixel alone until the first copy lands), the waiting tiles uploaded, and the
// texture put on kUnit. The game's active unit and unpack state are put back.
void RenderTick(void(APIENTRY* activeTex)(GLenum)) {
    GLint prevUnit = 0;
    glGetIntegerv(0x84E0 /* GL_ACTIVE_TEXTURE */, &prevUnit);
    activeTex(0x84C0 /* GL_TEXTURE0 */ + kUnit);
    if (!g_glTex) {
        glGenTextures(1, &g_glTex);
        glBindTexture(GL_TEXTURE_2D, g_glTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F /* GL_CLAMP_TO_EDGE */);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
        const std::vector<uint8_t> zero(size_t(kGrid) * kGrid * 4, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kGrid, kGrid, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero.data());
        glGenTextures(1, &g_blank);
        glBindTexture(GL_TEXTURE_2D, g_blank);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero.data());
    }
    const auto t0 = std::chrono::steady_clock::now();
    glBindTexture(GL_TEXTURE_2D, g_glTex);
    std::vector<int> now;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        const size_t n = (std::min)(g_pending.size(), size_t(kTilesPerFrame));
        now.assign(g_pending.begin(), g_pending.begin() + n);
        g_pending.erase(g_pending.begin(), g_pending.begin() + n);
        for (int id : now) g_queued[id] = 0;
    }
    if (!now.empty()) {
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, kGrid);
        for (int id : now) {
            const int x0 = (id % kTiles) * kTile, y0 = (id / kTiles) * kTile;
            const int w = (std::min)(kTile, kGrid - x0), h = (std::min)(kTile, kGrid - y0);
            glTexSubImage2D(GL_TEXTURE_2D, 0, x0, y0, w, h, GL_RGBA, GL_UNSIGNED_BYTE,
                            &g_tex[(size_t(y0) * kGrid + x0) * 4]);
        }
        glPopClientAttrib();
    }
    if (!g_shown.load()) glBindTexture(GL_TEXTURE_2D, g_blank);
    activeTex(GLenum(prevUnit));
    const long long us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    for (long long was = g_uploadUs.load(); us > was && !g_uploadUs.compare_exchange_weak(was, us);) {}
}


// ---- the terrain programs ---------------------------------------------------------------------
using U1iFn = void(APIENTRY*)(GLint, GLint);
using ActTexFn = void(APIENTRY*)(GLenum);
using GetSrcFn = void(APIENTRY*)(GLuint, GLsizei, GLsizei*, char*);
shaderswitch::Api g_gl;
U1iFn             g_u1i = nullptr;
ActTexFn          g_activeTex = nullptr;
GetSrcFn          g_getSource = nullptr;
Config            g_cfg;
std::atomic<bool> g_rescan{true};      // first frame, and each new event
constexpr GLuint  kScanMax = 4096;     // program handles walked
constexpr GLenum  kSourceLength = 0x8B88;

bool LoadGl() {
    auto proc = [](const char* n) -> void* {
        void* p = (void*)wglGetProcAddress(n);
        const uintptr_t v = reinterpret_cast<uintptr_t>(p);
        return (v <= 3 || p == (void*)-1) ? nullptr : p;   // drivers report a miss as 0..3 or -1
    };
    g_u1i = (U1iFn)proc("glUniform1iARB");
    g_activeTex = (ActTexFn)proc("glActiveTextureARB");
    g_getSource = (GetSrcFn)proc("glGetShaderSourceARB");
    return g_gl.Load(proc) && g_u1i && g_activeTex && g_getSource;
}

// Every terrain program the game has, relinked with the rut lines and its sampler on kUnit. A
// program already relinked holds the patched text, whose hash is no terrain's, so a rescan
// passes it by.
void Adopt() {
    int found = 0, done = 0, refused = 0;
    for (GLuint p = 1; p <= kScanMax; ++p) {
        if (!shaderswitch::IsProgram(g_gl, p)) continue;
        std::vector<shaderswitch::Change> ch;
        for (GLuint sh : shaderswitch::Attached(g_gl, p)) {
            GLint n = 0;
            g_gl.param(sh, kSourceLength, &n);
            if (n <= 1 || n > 65536) continue;
            std::string src(size_t(n), '\0');
            GLsizei got = 0;
            g_getSource(sh, n, &got, &src[0]);
            src.resize(got > 0 ? size_t(got) : 0);
            if (!IsTerrain(shaderup::Hash(src), src.size())) continue;
            std::string to = src;
            if (Patch(to, g_cfg.debug)) ch.push_back({sh, to, src});
        }
        if (ch.empty()) continue;
        ++found;
        std::string why;
        const auto out = shaderswitch::Relink(g_gl, p, ch, shaderswitch::Locations(g_gl, p), &why);
        if (out != shaderswitch::Outcome::Switched) {
            ++refused;
            Log("program %u could not take the rut lines (%s); %s", p, why.c_str(),
                out == shaderswitch::Outcome::Refused ? "left as it was" : "AND DID NOT GO BACK CLEANLY - restart the game");
            continue;
        }
        const GLint at = g_gl.uLoc(p, "zrut_layer");
        if (at < 0) continue;
        const GLuint prev = g_gl.handle(shaderswitch::kProgramObject);
        g_gl.use(p);
        g_u1i(at, kUnit);
        g_gl.use(prev);
        ++done;
    }
    while (glGetError() != GL_NO_ERROR) {}
    if (found) Log("%d terrain program(s) took the rut lines, %d refused", done, refused);
}

FILETIME IniTime() {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    GetFileAttributesExA((g_dir + "tellus.ini").c_str(), GetFileExInfoStandard, &fa);
    return fa.ftLastWriteTime;
}

// The A/B and the alignment check: show= and orient= take effect within a second, whether the
// menu or a hand edit changed the file.
void ReadIni() {
    const Config c = ParseIni(ReadFile(g_dir + "tellus.ini"));
    if (c.show != g_shown.load()) Log(c.show ? "shown" : "hidden (the game's own ground)");
    if (c.orient != g_orient.load()) Log("orient %d", c.orient);
    g_shown.store(c.show);
    g_orient.store(c.orient);
    g_cfg.show = c.show, g_cfg.keep = c.keep, g_cfg.orient = c.orient;
}

void WriteFile(const std::string& path, const std::string& text) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") || !f) return Log("could not write %s", path.c_str());
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
}

// ---- the profile: rut depth and the saved ruts ---------------------------------------------------
std::string g_save;   // the game's save folder, trailing backslash

std::string ProfileDir() {
    const std::string p = LineValue(ReadFile(g_save + "global.ini"), "lastprofile");
    return p.empty() ? "" : g_save + "profiles\\" + p + "\\";
}

float ProfileDepth() {
    const std::string v = LineValue(ReadFile(ProfileDir() + "profile.ini"), "testing_deformation_scale");
    return v.empty() ? kDepths[0] : float(std::atof(v.c_str()));
}

// The game reads testing_deformation_scale when a Testing session starts, so a new depth digs
// from the next session on.
void SetProfileDepth(float scale) {
    const std::string path = ProfileDir() + "profile.ini", text = ReadFile(path);
    if (text.empty()) return Log("rut depth: no profile.ini to write");
    char v[32];
    sprintf_s(v, "%.6f", scale);
    WriteFile(path, SetLine(text, "testing_deformation_scale", v));
    Log("rut depth %.2f written to %s", scale, path.c_str());
}

// keep=0: the ruts the game saved for each track (tracks\<track>\testing.dfm) are removed, so
// the next session starts on a fresh track. Run at game start and after each event, when the
// game has just written them.
void ClearSavedRuts() {
    if (g_cfg.keep) return;
    const std::string dir = ProfileDir() + "tracks\\";
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        const std::string f = dir + fd.cFileName + "\\testing.dfm";
        if (DeleteFileA(f.c_str())) Log("fresh track: removed the saved ruts of %s", fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

// ---- the menu: F6 on track ------------------------------------------------------------------------
struct SPluginQuad_t {
    float         m_aafPos[4][2];   // corners, 0..1, counter-clockwise from top-left
    int           m_iSprite;        // 0 = solid m_ulColor
    unsigned long m_ulColor;        // ABGR
};
struct SPluginString_t {
    char          m_szString[100];
    float         m_afPos[2];
    int           m_iFont;          // 1-based, into the fonts DrawInit handed over
    float         m_fSize;
    int           m_iJustify;       // 0 left, 1 centre, 2 right
    unsigned long m_ulColor;        // ABGR
};
SPluginQuad_t   g_quads[8];
SPluginString_t g_strs[12];
int             g_nQuads = 0, g_nStrs = 0;
char            g_fontName[64] = {0};

std::atomic<bool> g_menu{false};
std::atomic<int>  g_row{0};
std::atomic<int>  g_depth{0};       // index into kDepths, as the profile says
constexpr int     kRows = 3;

void Quad(float x0, float y0, float x1, float y1, unsigned long abgr) {
    if (g_nQuads >= int(sizeof(g_quads) / sizeof(g_quads[0]))) return;
    SPluginQuad_t& q = g_quads[g_nQuads++];
    const float c[4][2] = {{x0, y0}, {x0, y1}, {x1, y1}, {x1, y0}};
    std::memcpy(q.m_aafPos, c, sizeof(c));
    q.m_iSprite = 0;
    q.m_ulColor = abgr;
}

void Text(float x, float y, const char* t, unsigned long abgr, float size, int justify = 0) {
    if (g_nStrs >= int(sizeof(g_strs) / sizeof(g_strs[0]))) return;
    SPluginString_t& s = g_strs[g_nStrs++];
    strncpy_s(s.m_szString, t, _TRUNCATE);
    s.m_afPos[0] = x, s.m_afPos[1] = y;
    s.m_iFont = 1, s.m_fSize = size, s.m_iJustify = justify, s.m_ulColor = abgr;
}

void BuildMenu() {
    g_nQuads = g_nStrs = 0;
    if (!g_menu.load() || !g_fontName[0]) return;
    constexpr unsigned long kWhite = 0xF2FFFFFF, kDim = 0xB3FFFFFF, kPanel = 0xD9141414, kPick = 0xFF2F6FD9;
    const float x0 = 0.03f, x1 = 0.40f, y0 = 0.08f, row = 0.042f;
    Quad(x0, y0, x1, y0 + 0.07f + kRows * row + 0.05f, kPanel);
    Text(x0 + 0.015f, y0 + 0.015f, "Tellus", kWhite, 0.030f);
    char depth[40];
    sprintf_s(depth, "%.2fx", kDepths[g_depth.load()]);
    const char* names[kRows] = {"Rut shading", "Rut depth (next session)", "Keep ruts between sessions"};
    const char* values[kRows] = {g_cfg.show ? "On" : "Off", depth, g_cfg.keep ? "On" : "Off"};
    for (int i = 0; i < kRows; ++i) {
        const float y = y0 + 0.065f + i * row;
        if (i == g_row.load()) Quad(x0, y - 0.004f, x0 + 0.004f, y + row - 0.008f, kPick);
        Text(x0 + 0.015f, y, names[i], i == g_row.load() ? kWhite : kDim, 0.022f);
        Text(x1 - 0.015f, y, values[i], kWhite, 0.022f, 2);
    }
    Text(x0 + 0.015f, y0 + 0.07f + kRows * row + 0.012f, "Up/Down pick   Left/Right change   F6 close", kDim, 0.018f);
}

// Render thread: the keys, while the game has the keyboard.
void MenuKeys() {
    static bool was[5] = {};
    const int vk[5] = {VK_F6, VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT};
    bool hit[5];
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    for (int i = 0; i < 5; ++i) {
        const bool down = pid == GetCurrentProcessId() && (GetAsyncKeyState(vk[i]) & 0x8000) != 0;
        hit[i] = down && !was[i];
        was[i] = down;
    }
    if (hit[0]) {
        const bool open = !g_menu.load();
        if (open) g_depth.store(DepthIndex(ProfileDepth()));
        g_menu.store(open);
    }
    if (!g_menu.load()) return;
    if (hit[1]) g_row.store((g_row.load() + kRows - 1) % kRows);
    if (hit[2]) g_row.store((g_row.load() + 1) % kRows);
    const int step = hit[4] ? 1 : hit[3] ? -1 : 0;
    if (!step) return;
    std::string ini = ReadFile(g_dir + "tellus.ini");
    switch (g_row.load()) {
    case 0:
        g_cfg.show = !g_cfg.show;
        g_shown.store(g_cfg.show);
        Log(g_cfg.show ? "shown" : "hidden (the game's own ground)");
        WriteFile(g_dir + "tellus.ini", SetLine(ini, "show", g_cfg.show ? "1" : "0"));
        break;
    case 1: {
        const int d = std::clamp(g_depth.load() + step, 0, kDepthCount - 1);
        g_depth.store(d);
        SetProfileDepth(kDepths[d]);
        break;
    }
    default:
        g_cfg.keep = !g_cfg.keep;
        Log(g_cfg.keep ? "ruts kept between sessions" : "fresh track each session");
        WriteFile(g_dir + "tellus.ini", SetLine(ini, "keep", g_cfg.keep ? "1" : "0"));
    }
}

using SwapFn = BOOL(WINAPI*)(HDC);
SwapFn g_oSwap = nullptr;

BOOL WINAPI hkSwap(HDC dc) {
    static bool gl = false, tried = false;
    if (!tried) {
        tried = true;
        gl = LoadGl();
        if (!gl) Log("off: the driver lacks an ARB shader-object entry point");
    }
    if (gl) {
        RenderTick(g_activeTex);   // before Adopt: the texture is on kUnit when a program first draws
        if (g_rescan.exchange(false)) Adopt();
        MenuKeys();
        static ULONGLONG next = 0;
        static FILETIME seen{};
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 1000;
            const FILETIME ft = IniTime();
            if (CompareFileTime(&ft, &seen) != 0) seen = ft, ReadIni();
        }
    }
    return g_oSwap(dc);
}

}  // namespace
}  // namespace tellus

extern "C" {

__declspec(dllexport) char* GetModID() { return (char*)GAME_MXB.plugin_id; }
__declspec(dllexport) int GetModDataVersion() { return GAME_MXB.plugin_data_version; }
__declspec(dllexport) int GetInterfaceVersion() { return kPluginInterfaceVersion; }

__declspec(dllexport) int Startup(char* savePath) {
    using namespace tellus;
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       (LPCSTR)&Startup, &self);   // pinned: the hook and the worker run in this module
    char p[MAX_PATH] = {0};
    GetModuleFileNameA(self, p, MAX_PATH);
    g_dir = p;
    g_dir.resize(g_dir.find_last_of('\\') + 1);
    g_log = _fsopen((g_dir + "tellus.log").c_str(), "w", _SH_DENYWR);   // readable while the game runs
    Log("Tellus v" FROSTMOD_VERSION " (%s)", p);
    g_save = savePath ? savePath : "";
    if (!g_save.empty() && g_save.back() != '\\') g_save += '\\';
    g_cfg = ParseIni(ReadFile(g_dir + "tellus.ini"));
    ClearSavedRuts();
    g_shown.store(g_cfg.show);
    g_orient.store(g_cfg.orient);
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl) gl = LoadLibraryA("opengl32.dll");
    void* swap = gl ? (void*)GetProcAddress(gl, "wglSwapBuffers") : nullptr;
    const MH_STATUS st = MH_Initialize();
    if (!swap || (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) ||
        MH_CreateHook(swap, (void*)&hkSwap, (void**)&g_oSwap) != MH_OK || MH_EnableHook(swap) != MH_OK) {
        Log("off: wglSwapBuffers could not be hooked");
        return 3;
    }
    g_tex.assign(size_t(kGrid) * kGrid * 4, 0);
    g_queued.assign(size_t(kTiles) * kTiles, 0);
    g_run.store(true);
    g_worker = std::thread(Work);
    Log("on%s", g_cfg.debug ? " (debug: dug ground red, raised green)" : "");
    return 3;   // a telemetry rate, as FrostMod's plugins return; Tellus reads none
}

__declspec(dllexport) void RunTelemetry(void*, int, float, float) {}

// For Spectra, which places puddles where the ground is dug, as FrostMod's wet grip does: the
// layer's GL texture (RGBA8, kGrid^2, texel x along world x, y along world z; b = 0.5 + dug m / 1,
// + = dug) and where it lies. Render thread only. 0 until a track's layer has been read; filled
// whether or not rut shading is on.
__declspec(dllexport) unsigned TellusRutTexture(float* origin_xz, float* size_m) {
    std::lock_guard<std::mutex> lk(tellus::g_mx);
    if (!tellus::g_glTex || tellus::g_place[2] <= 0) return 0;
    origin_xz[0] = tellus::g_place[0], origin_xz[1] = tellus::g_place[1];
    size_m[0] = tellus::g_place[2], size_m[1] = tellus::g_place[3];
    return tellus::g_glTex;
}

__declspec(dllexport) void Shutdown() {
    using namespace tellus;
    MH_DisableHook(MH_ALL_HOOKS);
    g_run.store(false);
    if (g_worker.joinable()) g_worker.join();
    std::lock_guard<std::mutex> lk(g_logMu);
    if (g_log) std::fclose(g_log), g_log = nullptr;
}

// A new event may load another track: its terrain programs are looked for again.
__declspec(dllexport) void EventInit(void*, int) { tellus::g_rescan.store(true); }

// The game saves the track's ruts as the event closes; with keep=0 they go, off the game's thread,
// for the next few seconds while it writes.
__declspec(dllexport) void EventDeinit() {
    std::thread([] {
        for (int i = 0; i < 10; ++i) tellus::ClearSavedRuts(), std::this_thread::sleep_for(std::chrono::seconds(1));
    }).detach();
}

// The menu's font: the one FrostMod and MXB Coach draw with, embedded, written beside the plugin
// here, the one moment it is sure to be on disk before the game reads it.
__declspec(dllexport) int DrawInit(int* numSprites, char** spriteNames, int* numFonts, char** fontNames) {
    using namespace tellus;
    *numSprites = 0, *spriteNames = nullptr, *numFonts = 0, *fontNames = nullptr;
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)&DrawInit, &self);
    HRSRC res = FindResourceA(self, MAKEINTRESOURCEA(200), MAKEINTRESOURCEA(10));
    HGLOBAL data = res ? LoadResource(self, res) : nullptr;
    const void* p = data ? LockResource(data) : nullptr;
    const DWORD n = res ? SizeofResource(self, res) : 0;
    if (!p || !n) return Log("menu: no embedded font"), -1;
    CreateDirectoryA((g_dir + "tellus_data").c_str(), nullptr);
    WriteFile(g_dir + "tellus_data\\tellus.fnt", std::string(static_cast<const char*>(p), n));
    strcpy_s(g_fontName, "tellus_data\\tellus.fnt");
    *numFonts = 1, *fontNames = g_fontName;
    return 0;
}

// On track, spectating or in a replay: the menu, while F6 has it open.
__declspec(dllexport) void Draw(int, int* numQuads, void** quads, int* numStrings, void** strings) {
    using namespace tellus;
    BuildMenu();
    *numQuads = g_nQuads, *quads = g_quads, *numStrings = g_nStrs, *strings = g_strs;
}

}  // extern "C"
