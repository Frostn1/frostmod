// ruts.h's in-process part: copying the game's rut layer into the texture the terrain shaders
// read. A worker thread reads the layer once a second and re-encodes only the 64x64 tiles that
// moved; the render thread uploads at most kTilesPerFrame of them a frame.

#include "ruts.h"

#include "coachterrain.h"
#include "offsets.h"

#include <windows.h>
#include <GL/gl.h>

#include <atomic>
#include <cstdarg>
#include <chrono>
#include <mutex>
#include <thread>

namespace ruts {
namespace {

constexpr size_t kOffLayer   = 0x7A8;  // qword: int32 per cell, 16.16 fixed, positive = dug
constexpr size_t kOffVScale  = 0x760;  // float: metres the full uint16 height range spans
constexpr int    kTile       = 64;
constexpr int    kTiles      = (kGrid + kTile - 1) / kTile;
constexpr int    kTilesPerFrame = 64;

void (*g_log)(const char*) = nullptr;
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
    char b[400];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof(b), fmt, a);
    va_end(a);
    if (g_log) g_log(b);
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
        Log("[ruts] off: %s", why.c_str());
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
                        EncodeCell(cur.data(), kGrid, kGrid, c, r, m, dx, dz, 1.0f, &g_tex[(size_t(y) * kGrid + x) * 4]);
                    }
                ++tiles;
                std::lock_guard<std::mutex> lk(g_mx);
                if (!g_queued[id]) g_queued[id] = 1, g_pending.push_back(id);
            }
            if (tiles && t0 - told >= std::chrono::seconds(30)) {
                for (int32_t v : cur) if (v) ++nz, deepest = (std::max)(deepest, float(v) * m);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                Log("[ruts] layer %dx%d, %.1fx%.1f m at (%.1f, %.1f), vscale %.2f: %d cells dug, deepest %.3f m; "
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

}  // namespace

void Start(const Config& c, void (*log)(const char*)) {
    g_log = log;
    g_orient.store(c.orient);
    if (!c.on || g_run.exchange(true)) return;
    g_tex.assign(size_t(kGrid) * kGrid * 4, 0);
    g_queued.assign(size_t(kTiles) * kTiles, 0);
    g_worker = std::thread(Work);
}

void SetOrient(int orient) { g_orient.store(orient); }
void SetShown(bool shown) { g_shown.store(shown); }

void Stop(bool canBlock) {
    if (!g_run.exchange(false) || !g_worker.joinable()) return;
    if (canBlock) g_worker.join();
    else g_worker.detach();
}

// Render thread, context current: the texture made (all zeros: worn nowhere, so the shader
// leaves every pixel alone until the first copy lands), the waiting tiles uploaded, and the
// texture put on kUnit. The game's active unit and unpack state are put back.
void RenderTick(void(__stdcall* activeTex)(unsigned)) {
    if (!g_run.load() || !activeTex) return;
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

}  // namespace ruts
