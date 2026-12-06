// display_lite.dlo - live screens on models (a watch, a dash) from the game's own telemetry, with
// no MXB App and no FrostMod. A creator ships it with a model whose screen part is textured with a
// frost_custom<n> template (docs/DISPLAY_LITE.md); the rider drops it into <MX Bikes>\plugins.
//
// It is FrostMod's LAPTIMER path (src/frostmod.cpp) cut down: hooks on glTexImage2D and
// glDeleteTextures find the template among the game's uploads, and each frame, from the
// wglSwapBuffers hook, the screens in display_lite.ini are drawn and glTexSubImage2D'd into the
// texture. When FrostMod is in the game too, this copy draws nothing: FrostMod owns the
// frost_custom faces there (MXB App draws them), and two writers on one texture flicker.
#include <windows.h>
#include <GL/gl.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <mutex>
#include <share.h>
#include <string>
#include <vector>

#include "MinHook.h"
#include "displaylite.h"
#include "pluginsdk.h"

namespace {

using laptimer::Image;

std::string g_dir;    // the plugins folder, with a trailing backslash
std::string g_save;   // the game's save folder (mods\ is under it), trailing backslash
FILE*       g_log = nullptr;

void Log(const char* fmt, ...) {
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(g_log, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    va_list a;
    va_start(a, fmt);
    std::vfprintf(g_log, fmt, a);
    va_end(a);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

std::string ReadFile(const std::string& path) {
    std::string s;
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) return s;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
    std::fclose(f);
    return s;
}

// ---- what the game tells the plugin, under g_mu ----
std::mutex          g_mu;
laptimer::Laps      g_laps;
displaylite::Average g_avg;
displaylite::Values g_tele;           // rpm, gear, speed, redline, shift
displaylite::Config g_cfg;
std::string         g_pbKey;          // track|bike, once EventInit has named them
LARGE_INTEGER       g_sampleAt = {};  // QPC of the last telemetry sample
std::atomic<bool>   g_running{false};

// The personal best per track and bike, display_lite_pb.ini beside the plugin: "track|bike=ms".
std::string PbPath() { return g_dir + "display_lite_pb.ini"; }
int PbRead(const std::string& key) {
    const std::string all = ReadFile(PbPath()), want = key + "=";
    for (size_t at = 0; at < all.size();) {
        size_t nl = all.find('\n', at);
        if (nl == std::string::npos) nl = all.size();
        if (all.compare(at, want.size(), want) == 0) return std::atoi(all.c_str() + at + want.size());
        at = nl + 1;
    }
    return 0;
}
void PbSave(const std::string& key, double s) {
    const std::string all = ReadFile(PbPath()), want = key + "=";
    std::string out;
    for (size_t at = 0; at < all.size();) {
        size_t nl = all.find('\n', at);
        if (nl == std::string::npos) nl = all.size();
        const std::string line = all.substr(at, nl - at);
        if (!line.empty() && line.compare(0, want.size(), want) != 0) out += line + "\n";
        at = nl + 1;
    }
    out += want + std::to_string(std::lround(s * 1000.0)) + "\n";
    FILE* f = nullptr;
    if (fopen_s(&f, PbPath().c_str(), "wb") || !f) return;
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    Log("new personal best %s on %s", displaylite::Tenths(s).c_str(), key.c_str());
}

// The screens: display_lite.ini beside the bike (mods\bikes\<bike>\, for a bike in a folder), else
// beside this plugin (a bike in a .pkz, or gear).
void LoadConfig(const std::string& bike) {
    std::string path = g_save + "mods\\bikes\\" + bike + "\\display_lite.ini";
    std::string text = ReadFile(path);
    if (text.empty()) text = ReadFile(path = g_dir + "display_lite.ini");
    std::string bad;
    const displaylite::Config c = displaylite::Parse(text, &bad);
    Log(text.empty() ? "no display_lite.ini beside the bike or the plugin: every screen is the watch"
                     : "screens from %s", path.c_str());
    if (!bad.empty()) Log("lines not understood (skipped):\n%s", bad.c_str());
    std::lock_guard<std::mutex> lk(g_mu);
    g_cfg = c;
}

// The rider's number: race_number in the profile the game last opened (global.ini, lastprofile).
std::string IniValue(const std::string& text, const char* key) {
    const std::string want = std::string("\n") + key + "=";
    const size_t at = ("\n" + text).find(want);
    if (at == std::string::npos) return "";
    const size_t from = at + want.size() - 1, nl = text.find_first_of("\r\n", from);
    return text.substr(from, nl == std::string::npos ? std::string::npos : nl - from);
}
std::string RaceNumber() {
    const std::string profile = IniValue(ReadFile(g_save + "global.ini"), "lastprofile");
    const std::string n = IniValue(ReadFile(g_save + "profiles\\" + profile + "\\profile.ini"), "race_number");
    Log("race number %s (profile %s)", n.empty() ? "not found" : n.c_str(), profile.c_str());
    return n;
}

// ---- the faces: render thread only ----
struct Face {
    GLuint id = 0;
    int    w = 0, h = 0, levels = 1, channel = 0;
    laptimer::Orient o = laptimer::TOP_FIRST;
    std::vector<uint8_t> shown;   // the canvas last uploaded, so an unchanged screen costs no upload
    uint64_t nextAt = 0;          // an animated screen: next frame due (ms), 30 a second at most
};
std::vector<Face> g_faces;
bool g_yield = false;   // FrostMod is in the game: it draws the faces

using TexImage2D_t = void(APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
using DeleteTex_t  = void(APIENTRY*)(GLsizei, const GLuint*);
using Swap_t       = BOOL(WINAPI*)(HDC);
TexImage2D_t g_oTexImage2D = nullptr;
DeleteTex_t  g_oDeleteTex = nullptr;
Swap_t       g_oSwap = nullptr;

void OnUpload(GLenum target, GLint level, GLsizei w, GLsizei h, GLenum format, GLenum type, const void* px) {
    if (target != GL_TEXTURE_2D || g_yield) return;
    const bool candidate = level == 0 && px && type == GL_UNSIGNED_BYTE && w >= 64 && h >= 32;
    if (!candidate && g_faces.empty()) return;
    GLint bound = 0;
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &bound);
    if (bound == 0) return;
    if (level > 0) {
        for (Face& f : g_faces)
            if (f.id == (GLuint)bound && level + 1 > f.levels && level < 16) f.levels = level + 1;
        return;
    }
    for (size_t i = 0; i < g_faces.size(); ++i)
        if (g_faces[i].id == (GLuint)bound) { g_faces.erase(g_faces.begin() + i); break; }   // refilled
    const int bpp = format == GL_RGBA || format == 0x80E1 /*BGRA*/ ? 4 : format == GL_RGB || format == 0x80E0 ? 3 : 0;
    if (!candidate || !bpp || g_faces.size() >= 32) return;
    GLint pbo = 0, rowLen = 0, align = 4, skipR = 0, skipP = 0;
    glGetIntegerv(0x88EF /*GL_PIXEL_UNPACK_BUFFER_BINDING*/, &pbo);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLen);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skipR);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skipP);
    if (pbo || skipR || skipP || align <= 0) return;
    size_t stride = size_t(rowLen > 0 ? rowLen : w) * bpp;
    stride = (stride + align - 1) / align * align;
    laptimer::Kind kind = laptimer::K_LAP;
    int channel = 0;
    const laptimer::Orient o = laptimer::Detect((const uint8_t*)px, w, h, bpp, stride, &kind, &channel);
    if (o == laptimer::NOT_A_TIMER || kind != laptimer::K_CUSTOM) return;
    Face f;
    f.id = (GLuint)bound, f.w = w, f.h = h, f.o = o, f.channel = channel;
    g_faces.push_back(f);
    Log("texture %u (%dx%d) is a frost_custom%d screen", f.id, w, h, channel);
}

void APIENTRY hkTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border,
                           GLenum format, GLenum type, const void* px) {
    OnUpload(target, level, w, h, format, type, px);
    g_oTexImage2D(target, level, ifmt, w, h, border, format, type, px);
}

void APIENTRY hkDeleteTex(GLsizei n, const GLuint* ids) {
    for (GLsizei i = 0; ids && i < n; ++i)
        for (size_t k = 0; k < g_faces.size(); ++k)
            if (g_faces[k].id == ids[i]) { g_faces.erase(g_faces.begin() + k); break; }
    g_oDeleteTex(n, ids);
}

// The canvas stretched over the whole texture and into it, with every mip level the game made.
void Upload(const Face& f, const Image& canvas) {
    using GenMip_t = void(APIENTRY*)(GLenum);
    static GenMip_t genMip = [] {
        auto p = (GenMip_t)wglGetProcAddress("glGenerateMipmap");
        if (reinterpret_cast<uintptr_t>(p) <= 3) p = (GenMip_t)wglGetProcAddress("glGenerateMipmapEXT");
        return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p;
    }();
    static Image im;
    static std::vector<uint8_t> a, b;
    laptimer::Scale(canvas.px.data(), canvas.w, canvas.h, im, f.w, f.h);
    laptimer::ToUpload(im.px, f.w, f.h, f.o);
    glBindTexture(GL_TEXTURE_2D, f.id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, f.w, f.h, GL_RGBA, GL_UNSIGNED_BYTE, im.px.data());
    if (f.levels > 1 && genMip) { genMip(GL_TEXTURE_2D); return; }
    a = im.px;
    int w = f.w, h = f.h;
    for (int lvl = 1; lvl < f.levels; ++lvl) {
        int ow, oh;
        laptimer::Half(a, w, h, b, ow, oh);
        glTexSubImage2D(GL_TEXTURE_2D, lvl, 0, 0, ow, oh, GL_RGBA, GL_UNSIGNED_BYTE, b.data());
        a.swap(b), w = ow, h = oh;
    }
}

// FrostMod takes this name in every game it runs in (src/frostmod.cpp, ClaimProcess).
bool FrostModHere() {
    char name[64];
    sprintf_s(name, "Local\\FrostModActive-%lu", GetCurrentProcessId());
    HANDLE h = OpenMutexA(SYNCHRONIZE, FALSE, name);
    if (h) CloseHandle(h);
    return h != nullptr;
}

void Frame() {
    static uint64_t nextCheck = 0;
    if (GetTickCount64() >= nextCheck) {
        nextCheck = GetTickCount64() + 2000;
        if (FrostModHere()) {
            g_yield = true;
            g_faces.clear();
            Log("FrostMod is in this game: it draws the frost_custom screens, display-lite stands down");
        }
    }
    if (g_yield || g_faces.empty()) return;
    displaylite::Config cfg;
    displaylite::Values v;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        double ahead = 0;   // the real time since the last sample: the lap runs smoothly between samples
        if (g_running.load() && g_sampleAt.QuadPart) {
            LARGE_INTEGER now, fq;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&fq);
            ahead = double(now.QuadPart - g_sampleAt.QuadPart) / double(fq.QuadPart);
            if (ahead < 0 || ahead > 0.1) ahead = 0;
        }
        const laptimer::View lv = g_laps.view(ahead);
        v = g_tele;
        v.live = lv.live, v.last = lv.last, v.pb = lv.pb, v.avg = g_avg.value();
        cfg = g_cfg;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    v.hour = t.wHour, v.minute = t.wMinute;
    const uint64_t now = GetTickCount64();
    v.t = double(now % 86400000ull) / 1000.0;
    static int lastGear = 0;
    static double shiftAt = -1e9;
    if (v.gear != lastGear) lastGear = v.gear, shiftAt = v.t;
    v.shiftAt = shiftAt;

    static Image canvas;
    bool bound = false;
    for (Face& f : g_faces) {
        const displaylite::Spec& spec = cfg.spec[f.channel];
        if (spec.animated()) {
            if (now < f.nextAt) continue;
            f.nextAt = now + 33;
        }
        displaylite::Draw(canvas, spec, v);
        if (canvas.px == f.shown) continue;
        if (!bound) {
            GLint pbo = 0;   // the game has an unpack buffer bound: try next frame
            glGetIntegerv(0x88EF /*GL_PIXEL_UNPACK_BUFFER_BINDING*/, &pbo);
            if (pbo) return;
            bound = true;
            glPushAttrib(GL_TEXTURE_BIT);
            glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_FALSE);
            glPixelStorei(GL_UNPACK_LSB_FIRST, GL_FALSE);
        }
        Upload(f, canvas);
        f.shown = canvas.px;
    }
    if (bound) {
        glPopClientAttrib();
        glPopAttrib();
    }
}

BOOL WINAPI hkSwap(HDC dc) {
    Frame();
    return g_oSwap(dc);
}

bool Hook() {
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl) gl = LoadLibraryA("opengl32.dll");
    const MH_STATUS st = MH_Initialize();
    if (!gl || (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)) return false;
    struct H { const char* n; void* d; void** o; };
    const H hs[] = {{"glTexImage2D", (void*)&hkTexImage2D, (void**)&g_oTexImage2D},
                    {"glDeleteTextures", (void*)&hkDeleteTex, (void**)&g_oDeleteTex},
                    {"wglSwapBuffers", (void*)&hkSwap, (void**)&g_oSwap}};
    for (const H& h : hs) {
        void* t = (void*)GetProcAddress(gl, h.n);
        if (!t || MH_CreateHook(t, h.d, h.o) != MH_OK) { Log("could not hook %s", h.n); return false; }
    }
    return MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
}

}  // namespace

extern "C" {

__declspec(dllexport) char* GetModID() { return (char*)GAME_MXB.plugin_id; }
__declspec(dllexport) int GetModDataVersion() { return GAME_MXB.plugin_data_version; }
__declspec(dllexport) int GetInterfaceVersion() { return kPluginInterfaceVersion; }

__declspec(dllexport) int Startup(char* savePath) {
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       (LPCSTR)&Startup, &self);   // pinned: the hooks point into this module
    char p[MAX_PATH] = {0};
    GetModuleFileNameA(self, p, MAX_PATH);
    g_dir = p;
    g_dir.resize(g_dir.find_last_of('\\') + 1);
    g_save = savePath ? savePath : "";
    if (!g_save.empty() && g_save.back() != '\\') g_save += '\\';
    g_log = _fsopen((g_dir + "display_lite.log").c_str(), "w", _SH_DENYWR);   // readable while the game runs
    if (FrostModHere()) {
        g_yield = true;
        Log("FrostMod is in this game: it draws the frost_custom screens, display-lite stands down");
    } else {
        Log(Hook() ? "on: model screens textured with a frost_custom template show live data"
                   : "off: the GL hooks did not go in");
    }
    return 1;   // telemetry at 50 Hz: the rpm moves smoothly
}

__declspec(dllexport) void Shutdown() {
    MH_DisableHook(MH_ALL_HOOKS);
    if (g_log) std::fclose(g_log), g_log = nullptr;
}

__declspec(dllexport) void EventInit(void* data, int size) {
    if (!data || size < (int)sizeof(sdk_mxb::SPluginsBikeEvent_t)) return;
    const auto* e = (const sdk_mxb::SPluginsBikeEvent_t*)data;
    const std::string bike(e->m_szBikeID, strnlen(e->m_szBikeID, 100)), track(e->m_szTrackID, strnlen(e->m_szTrackID, 100));
    LoadConfig(bike);
    const std::string number = RaceNumber();
    const int pb = PbRead(track + "|" + bike);
    std::lock_guard<std::mutex> lk(g_mu);
    g_laps.reset();
    g_avg.reset();
    g_pbKey = track + "|" + bike;
    g_laps.set_pb(pb > 0 ? pb / 1000.0 : -1);
    g_tele.redline = e->m_iLimiter > 0 ? e->m_iLimiter : e->m_iMaxRPM;
    g_tele.shift = e->m_iShiftRPM;
    g_tele.number = number;
}

__declspec(dllexport) void RunInit(void*, int) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_laps.restart();   // on track again: no lap until the line; last, best and average stay
    g_sampleAt.QuadPart = 0;
}
__declspec(dllexport) void RunStart() { g_running.store(true); }
__declspec(dllexport) void RunStop() { g_running.store(false); }
__declspec(dllexport) void RunDeinit() { g_running.store(false); }

__declspec(dllexport) void RunTelemetry(void* data, int size, float time, float pos) {
    if (!data || size < (int)sizeof(sdk::VehicleDataPrefix)) return;
    const auto* d = (const sdk::VehicleDataPrefix*)data;
    std::lock_guard<std::mutex> lk(g_mu);
    g_laps.on_sample(time, pos);
    QueryPerformanceCounter(&g_sampleAt);
    g_tele.rpm = d->m_iRPM, g_tele.gear = d->m_iGear, g_tele.speed = d->m_fSpeedometer;
}

__declspec(dllexport) void RunLap(void* data, int size) {
    if (!data || size < 12) return;
    int32_t lap[3];   // SPluginsBikeLap_t: lap number, invalid, time ms
    std::memcpy(lap, data, sizeof(lap));
    std::string key;
    double pb = -1;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (lap[1] == 0 && lap[2] > 0) g_avg.add(lap[2] / 1000.0);
        Log("lap %s%s, average %s", displaylite::Tenths(lap[2] / 1000.0).c_str(), lap[1] ? " (invalid)" : "",
            displaylite::Tenths(g_avg.value()).c_str());
        if (!g_laps.on_lap(data, size)) return;
        key = g_pbKey, pb = g_laps.pb();
    }
    if (!key.empty()) PbSave(key, pb);
}

}  // extern "C"
