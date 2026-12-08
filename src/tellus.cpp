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

// The A/B and the alignment check: show= and orient= take effect within a second.
void ReadIni() {
    const Config c = ParseIni(ReadFile(g_dir + "tellus.ini"));
    if (c.show != g_shown.load()) Log(c.show ? "shown" : "hidden (the game's own ground)");
    if (c.orient != g_orient.load()) Log("orient %d", c.orient);
    g_shown.store(c.show);
    g_orient.store(c.orient);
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

__declspec(dllexport) int Startup(char*) {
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
    g_cfg = ParseIni(ReadFile(g_dir + "tellus.ini"));
    g_shown.store(g_cfg.show);
    g_orient.store(g_cfg.orient);
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl) gl = LoadLibraryA("opengl32.dll");
    void* swap = gl ? (void*)GetProcAddress(gl, "wglSwapBuffers") : nullptr;
    const MH_STATUS st = MH_Initialize();
    if (!swap || (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) ||
        MH_CreateHook(swap, (void*)&hkSwap, (void**)&g_oSwap) != MH_OK || MH_EnableHook(swap) != MH_OK) {
        Log("off: wglSwapBuffers could not be hooked");
        return -1;
    }
    g_tex.assign(size_t(kGrid) * kGrid * 4, 0);
    g_queued.assign(size_t(kTiles) * kTiles, 0);
    g_run.store(true);
    g_worker = std::thread(Work);
    Log("on%s", g_cfg.debug ? " (debug: dug ground red, raised green)" : "");
    return -1;   // no telemetry wanted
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

}  // extern "C"
