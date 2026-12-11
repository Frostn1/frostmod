// animate.dlo - live screens on models (a watch, a dash) from the game's own telemetry, with
// no MXB App and no FrostMod. A creator ships it with a model whose screen part is textured with a
// frost_custom<n> template (docs/ANIMATE.md); the rider drops it into <MX Bikes>\plugins.
//
// It is FrostMod's LAPTIMER path (src/frostmod.cpp) cut down: hooks on glTexImage2D and
// glDeleteTextures find the template among the game's uploads, and each frame, from the
// wglSwapBuffers hook, the screens in animate.ini are drawn and glTexSubImage2D'd into the
// texture. With FrostMod in the game too, a channel MXB App is drawing through FrostMod is left to
// it (two writers on one texture flicker); every other channel stays this plugin's.
#include <windows.h>
#include <GL/gl.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <memory>
#include <mutex>
#include <share.h>
#include <string>
#include <vector>

#include "MinHook.h"
#include "displayfeed.h"
#include "animate.h"
#include "animate_lottie.h"
#include "animate_menu.h"
#include "pluginsdk.h"
#include "selfupdate.h"

namespace {

using laptimer::Image;

std::string g_self;   // this plugin's file
std::string g_dir;    // the plugins folder, with a trailing backslash
std::string g_save;   // the game's save folder (mods\ is under it), trailing backslash
FILE*       g_log = nullptr;
std::mutex  g_logMu;  // the update thread logs too, and may still be at it when Shutdown closes the log

void Log(const char* fmt, ...) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[4096];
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
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
    std::fclose(f);
    return s;
}

// ---- what the game tells the plugin, under g_mu ----
std::mutex          g_mu;
laptimer::Laps      g_laps;
animate::Average g_avg;
animate::Values g_tele;           // rpm, gear, speed, redline, shift
animate::Config g_cfg;
std::string         g_bike;           // the bike's folder name, from EventInit
std::string         g_pbKey;         // track|bike, once EventInit has named them
LARGE_INTEGER       g_sampleAt = {};  // QPC of the last telemetry sample
std::atomic<bool>   g_running{false};
std::atomic<bool>   g_inEvent{false};    // between EventInit and EventDeinit
animate::Race       g_race;              // RaceSession / RaceClassification / RaceTrackPosition
animate::V3         g_mePos;             // our telemetry position, to find our own race number
bool                g_mePosOk = false;

// The personal best per track and bike, animate_pb.ini beside the plugin: "track|bike=ms".
std::string PbPath() { return g_dir + "animate_pb.ini"; }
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
    Log("new personal best %s on %s", animate::Tenths(s).c_str(), key.c_str());
}

// The screens: animate.ini beside the bike (mods\bikes\<bike>\, for a bike in a folder), else
// beside this plugin (a bike in a .pkz, or gear).
void LoadConfig(const std::string& bike) {
    std::string path = g_save + "mods\\bikes\\" + bike + "\\animate.ini";
    std::string text = ReadFile(path);
    if (text.empty()) text = ReadFile(path = g_dir + "animate.ini");
    std::string bad;
    const animate::Config c = animate::Parse(text, &bad);
    Log(text.empty() ? "no animate.ini beside the bike or the plugin: only packs made for this bike show"
                     : "screens from %s", path.c_str());
    if (!bad.empty()) Log("lines not understood (skipped):\n%s", bad.c_str());
    std::lock_guard<std::mutex> lk(g_mu);
    g_cfg = c;
}

// ---- animation packs: plugins\animate\packs\<folder>\pack.ini and its pngs ----
std::string PacksDir() { return g_dir + "animate\\packs\\"; }

bool DecodePng(const std::string& bytes, Image& out) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // already set up on this thread either way is fine
    IWICImagingFactory* f = nullptr;
    IWICStream* st = nullptr;
    IWICBitmapDecoder* d = nullptr;
    IWICBitmapFrameDecode* fr = nullptr;
    IWICFormatConverter* cv = nullptr;
    UINT W = 0, H = 0;
    bool ok = !bytes.empty() &&
              SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
              SUCCEEDED(f->CreateStream(&st)) &&
              SUCCEEDED(st->InitializeFromMemory((BYTE*)bytes.data(), DWORD(bytes.size()))) &&
              SUCCEEDED(f->CreateDecoderFromStream(st, nullptr, WICDecodeMetadataCacheOnDemand, &d)) &&
              SUCCEEDED(d->GetFrame(0, &fr)) && SUCCEEDED(f->CreateFormatConverter(&cv)) &&
              SUCCEEDED(cv->Initialize(fr, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
              SUCCEEDED(cv->GetSize(&W, &H)) && W > 0 && H > 0 && W <= 4096 && H <= 4096;
    if (ok) {
        out.init(int(W), int(H));
        ok = SUCCEEDED(cv->CopyPixels(nullptr, W * 4, UINT(out.px.size()), out.px.data()));
    }
    if (cv) cv->Release();
    if (fr) fr->Release();
    if (d) d->Release();
    if (st) st->Release();
    if (f) f->Release();
    return ok;
}

// Every file's time under packs\, so an edited or added pack is picked up while the game runs.
uint64_t PacksStamp() {
    uint64_t sum = 0;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((PacksDir() + "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        WIN32_FIND_DATAA f2;
        HANDLE h2 = FindFirstFileA((PacksDir() + fd.cFileName + "\\*").c_str(), &f2);
        if (h2 == INVALID_HANDLE_VALUE) continue;
        do sum = sum * 31 + f2.ftLastWriteTime.dwLowDateTime + f2.nFileSizeLow + 1;
        while (FindNextFileA(h2, &f2));
        FindClose(h2);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return sum;
}

using Packs = std::shared_ptr<const std::vector<animate::Pack>>;

// A pack that can't be read is skipped with its reason in the log; the rest load.
Packs ScanPacks() {
    auto all = std::make_shared<std::vector<animate::Pack>>();
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((PacksDir() + "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return all;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        const std::string dir = PacksDir() + fd.cFileName + "\\", text = ReadFile(dir + "pack.ini");
        if (text.empty()) { Log("pack %s skipped: no pack.ini", fd.cFileName); continue; }
        std::string bad;
        animate::Pack p = animate::ParsePack(text, &bad);
        p.folder = fd.cFileName;
        if (p.name.empty()) p.name = p.folder;
        bool ok = bad.find("[pack] has no channel") == std::string::npos && bad.find("has no file") == std::string::npos;
        for (animate::Layer& l : p.layers) {
            if (!ok || l.file.empty()) continue;
            if (!DecodePng(ReadFile(dir + l.file), l.pic)) { bad += l.file + ": not a png that could be read\n"; ok = false; }
            else if (l.kind == animate::L_FRAMES && (l.pic.w < l.cols || l.pic.h < l.rows)) { bad += l.file + ": smaller than its cols x rows\n"; ok = false; }
        }
        if (!ok) { Log("pack %s skipped:\n%s", fd.cFileName, bad.c_str()); continue; }
        if (!bad.empty()) Log("pack %s: lines not understood (skipped):\n%s", fd.cFileName, bad.c_str());
        Log("pack %s: \"%s\" by %s, %zu layers", fd.cFileName, p.name.c_str(), p.author.empty() ? "-" : p.author.c_str(), p.layers.size());
        all->push_back(std::move(p));
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(all->begin(), all->end(), [](const animate::Pack& a, const animate::Pack& b) { return a.folder < b.folder; });
    return all;
}

// The rider's pick per bike and channel, plugins\animate\choice.ini: "bike|6=folder", "" = the
// model's own screen from animate.ini.
std::string ChoicePath() { return g_dir + "animate\\choice.ini"; }
std::string ChoiceRead(const std::string& key) {
    const std::string all = ReadFile(ChoicePath()), want = key + "=";
    for (size_t at = 0; at < all.size();) {
        size_t nl = all.find('\n', at);
        if (nl == std::string::npos) nl = all.size();
        if (all.compare(at, want.size(), want) == 0) return animate::Trim(all.substr(at + want.size(), nl - at - want.size()));
        at = nl + 1;
    }
    return "";
}
void ChoiceSave(const std::string& key, const std::string& folder) {
    const std::string all = ReadFile(ChoicePath()), want = key + "=";
    std::string out;
    for (size_t at = 0; at < all.size();) {
        size_t nl = all.find('\n', at);
        if (nl == std::string::npos) nl = all.size();
        const std::string line = all.substr(at, nl - at);
        if (!line.empty() && line.compare(0, want.size(), want) != 0) out += line + "\n";
        at = nl + 1;
    }
    out += want + folder + "\n";
    CreateDirectoryA((g_dir + "animate").c_str(), nullptr);
    FILE* f = nullptr;
    if (fopen_s(&f, ChoicePath().c_str(), "wb") || !f) return;
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
}

// ] next and [ previous, read from the game's own DirectInput keyboard reads (free in its default
// controls, and the same buttons the game integration uses for its screens). \ turns glow off and on.
// While the menu is open the game reads no keys and no mouse, as with the Spectra menu.
std::atomic<int> g_step{0};
std::atomic<bool> g_glowOff{false};
using DiGetState = HRESULT(STDMETHODCALLTYPE*)(IDirectInputDevice8A*, DWORD, LPVOID);
using DiGetData = HRESULT(STDMETHODCALLTYPE*)(IDirectInputDevice8A*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
DiGetState g_oDiState[4] = {};
DiGetData g_oDiData[4] = {};
void* g_diStateAt[4] = {};
void* g_diDataAt[4] = {};
int g_diStates = 0, g_diDatas = 0;
std::mutex g_diMu;
std::vector<std::pair<IDirectInputDevice8A*, bool>> g_diKinds;   // keyboard or mouse, per device the game reads

bool KeyboardOrMouse(IDirectInputDevice8A* d) {
    {
        std::lock_guard<std::mutex> lk(g_diMu);
        for (const auto& k : g_diKinds)
            if (k.first == d) return k.second;
    }
    DIDEVCAPS caps{sizeof(caps)};
    const bool km = SUCCEEDED(d->GetCapabilities(&caps)) &&
        (GET_DIDEVICE_TYPE(caps.dwDevType) == DI8DEVTYPE_KEYBOARD || GET_DIDEVICE_TYPE(caps.dwDevType) == DI8DEVTYPE_MOUSE);
    std::lock_guard<std::mutex> lk(g_diMu);
    g_diKinds.emplace_back(d, km);
    return km;
}

HRESULT DiState(DiGetState orig, IDirectInputDevice8A* d, DWORD cb, LPVOID data) {
    const HRESULT hr = orig(d, cb, data);
    if (FAILED(hr) || !data) return hr;
    if (animate_menu::open) {
        if (KeyboardOrMouse(d)) std::memset(data, 0, cb);
        return hr;
    }
    if (cb == 256) {   // 256 bytes: a keyboard (joysticks and mice are other sizes)
        static bool nextDown = false, prevDown = false, glowDown = false;
        const bool n = ((const uint8_t*)data)[DIK_RBRACKET] & 0x80, p = ((const uint8_t*)data)[DIK_LBRACKET] & 0x80;
        const bool g = ((const uint8_t*)data)[DIK_BACKSLASH] & 0x80;
        if (n && !nextDown) ++g_step;
        if (p && !prevDown) --g_step;
        if (g && !glowDown) g_glowOff = !g_glowOff;
        nextDown = n, prevDown = p, glowDown = g;
    }
    return hr;
}

HRESULT DiData(DiGetData orig, IDirectInputDevice8A* d, DWORD cb, LPDIDEVICEOBJECTDATA data, LPDWORD n, DWORD flags) {
    const HRESULT hr = orig(d, cb, data, n, flags);
    if (SUCCEEDED(hr) && n && !(flags & DIGDD_PEEK) && animate_menu::open && KeyboardOrMouse(d)) *n = 0;
    return hr;
}

// One hook per distinct function: the A and W interfaces, keyboard and mouse, may or may not share them.
#define DI_HOOKS(N)                                                                                     \
    HRESULT STDMETHODCALLTYPE hkDiState##N(IDirectInputDevice8A* d, DWORD cb, LPVOID p) {                       \
        return DiState(g_oDiState[N], d, cb, p);                                                                \
    }                                                                                                           \
    HRESULT STDMETHODCALLTYPE hkDiData##N(IDirectInputDevice8A* d, DWORD cb, LPDIDEVICEOBJECTDATA p, LPDWORD n, \
                                          DWORD f) {                                                            \
        return DiData(g_oDiData[N], d, cb, p, n, f);                                                            \
    }
DI_HOOKS(0)
DI_HOOKS(1)
DI_HOOKS(2)
DI_HOOKS(3)
#undef DI_HOOKS

bool HookDi(void* fn, bool data) {
    void** at = data ? g_diDataAt : g_diStateAt;
    int& count = data ? g_diDatas : g_diStates;
    for (int i = 0; i < count; ++i)
        if (at[i] == fn) return true;
    if (count == 4) return false;
    static void* states[] = {(void*)&hkDiState0, (void*)&hkDiState1, (void*)&hkDiState2, (void*)&hkDiState3};
    static void* datas[] = {(void*)&hkDiData0, (void*)&hkDiData1, (void*)&hkDiData2, (void*)&hkDiData3};
    void** orig = data ? (void**)&g_oDiData[count] : (void**)&g_oDiState[count];
    if (MH_CreateHook(fn, data ? datas[count] : states[count], orig) != MH_OK) return false;
    at[count++] = fn;
    return true;
}

// GetDeviceState and GetDeviceData are shared by every device of a kind; devices of our own find them.
void HookKeys() {
    HMODULE dll = LoadLibraryA("dinput8.dll");
    using Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    auto create = dll ? (Create)GetProcAddress(dll, "DirectInput8Create") : nullptr;
    bool keys = false;
    for (int wide = 0; create && wide < 2; ++wide) {
        IUnknown* di = nullptr;
        if (FAILED(create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, wide ? IID_IDirectInput8W : IID_IDirectInput8A, (void**)&di, nullptr)))
            continue;
        for (const GUID* guid : {&GUID_SysKeyboard, &GUID_SysMouse}) {
            IDirectInputDevice8A* dev = nullptr;
            if (FAILED(((IDirectInput8A*)di)->CreateDevice(*guid, &dev, nullptr))) continue;
            void** vt = *(void***)dev;
            const bool ok = HookDi(vt[9], false) && HookDi(vt[10], true);
            keys |= ok && guid == &GUID_SysKeyboard;
            dev->Release();
        }
        di->Release();
    }
    Log(keys ? "] and [ switch the screens' packs" : "keyboard not found: the packs can't be switched in game");
}

// The rider's number: race_number in the profile the game last opened (global.ini, lastprofile).
std::string IniValue(const std::string& text, const char* key) {
    const std::string want = std::string("\n") + key + "=";
    const size_t at = ("\n" + text).find(want);
    if (at == std::string::npos) return "";
    const size_t from = at + want.size() - 1, nl = text.find_first_of("\r\n", from);
    return text.substr(from, nl == std::string::npos ? std::string::npos : nl - from);
}
std::string ProfileIni() {
    return ReadFile(g_save + "profiles\\" + IniValue(ReadFile(g_save + "global.ini"), "lastprofile") + "\\profile.ini");
}
std::string RaceNumber() {
    const std::string n = IniValue(ProfileIni(), "race_number");
    Log("race number %s", n.empty() ? "not found" : n.c_str());
    return n;
}

// ---- animated paints: a .pnt whose tail carries Animate's frames (layout in tools\animpnt.py) ----
// The game reads only the paint's textures and shows the first frame as an ordinary paint.
struct PaintAnim {
    std::string file;
    std::vector<Image> frames;
    double fps = 12, phase = 0;
    int drive = 0;   // 0 time, 1 rpm, 2 speed: the faster, the faster it plays
    std::vector<GLuint> tex;   // the frames on the GPU, made at first sight of the paint
    lottie::PlayerPtr lottie{nullptr, nullptr};   // effect=lottie (MXBANIM2): frames[0] is the still
    const uint8_t* fresh = nullptr;   // this game frame's new Lottie frame, for every texture showing the paint
    double lottieDt = 0;              // game time since the Lottie last advanced
    uint64_t lottieAt = 0;            // next Lottie update due (ms): ~80 a second, as the frame paints
    int freshAt = 0, texAt = 0;       // Lottie frames taken / the one in tex[0]
};
std::vector<PaintAnim> g_paints;   // read at Startup; the render thread's after that

bool ReadPaintAnim(const std::string& path, PaintAnim& a) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) return false;
    char foot[12] = {};
    uint32_t len = 0;
    std::string t;
    if (!_fseeki64(f, -12, SEEK_END) && std::fread(foot, 1, 12, f) == 12 && (!std::memcmp(foot + 4, "MXBANIM1", 8) || !std::memcmp(foot + 4, "MXBANIM2", 8))) {
        std::memcpy(&len, foot, 4);
        if (len >= 16 && !_fseeki64(f, -int64_t(len), SEEK_END)) {
            t.resize(len);
            if (std::fread(&t[0], 1, len, f) != len) t.clear();
        }
    }
    std::fclose(f);
    if (t.empty()) return false;
    uint32_t n = 0;
    std::memcpy(&n, t.data(), 4);
    struct Blob { std::string name; uint32_t off = 0, len = 0; };
    std::vector<Blob> blobs;
    size_t at = 4;
    for (uint32_t i = 0; i < n; ++i) {
        uint16_t nl = 0;
        if (at + 2 > t.size()) return false;
        std::memcpy(&nl, &t[at], 2);
        if ((at += 2) + nl + 8 > t.size()) return false;
        Blob b;
        b.name = t.substr(at, nl);
        std::memcpy(&b.off, &t[at + nl], 4);
        std::memcpy(&b.len, &t[at + nl + 4], 4);
        at += nl + 8;
        blobs.push_back(b);
    }
    std::string lottieName, maskName, json;
    Image mask;
    for (const Blob& b : blobs) {
        if (at + size_t(b.off) + b.len > t.size() - 12) return false;
        const std::string data = t.substr(at + b.off, b.len);
        if (b.name == "paint.ini") {
            const std::string fps = IniValue(data, "fps"), drive = IniValue(data, "drive");
            if (!fps.empty()) a.fps = std::atof(fps.c_str());
            a.drive = drive == "rpm" ? 1 : drive == "speed" ? 2 : 0;
            if (IniValue(data, "effect") == "lottie") lottieName = IniValue(data, "lottie"), maskName = IniValue(data, "mask");
            continue;
        }
        if (!lottieName.empty() && b.name == lottieName) { json = data; continue; }
        if (!maskName.empty() && b.name == maskName) {
            if (!DecodePng(data, mask)) return false;
            continue;
        }
        Image im;
        if (!DecodePng(data, im) || (!a.frames.empty() && (im.w != a.frames[0].w || im.h != a.frames[0].h))) return false;
        a.frames.push_back(std::move(im));
    }
    if (!lottieName.empty()) {
        if (a.frames.empty() || mask.w != a.frames[0].w || mask.h != a.frames[0].h) return false;
        a.lottie = lottie::Make(json, a.frames[0].px.data(), mask.px.data(), mask.w, mask.h);
        return a.lottie != nullptr;
    }
    return !a.frames.empty() && a.fps > 0;
}

// Every bike's paints: the paint a rider picks can change without the plugin hearing of it.
void LoadPaints() {
    const std::string bikes = g_save + "mods\\bikes\\";
    WIN32_FIND_DATAA b, p;
    HANDLE hb = FindFirstFileA((bikes + "*").c_str(), &b);
    if (hb == INVALID_HANDLE_VALUE) return;
    do {
        if (!(b.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || b.cFileName[0] == '.') continue;
        const std::string dir = bikes + b.cFileName + "\\paints\\";
        HANDLE hp = FindFirstFileA((dir + "*.pnt").c_str(), &p);
        if (hp == INVALID_HANDLE_VALUE) continue;
        do {
            PaintAnim a;
            a.file = std::string(b.cFileName) + "\\" + p.cFileName;
            if (!ReadPaintAnim(dir + p.cFileName, a)) continue;
            if (a.lottie) Log("animated paint %s: Lottie %dx%d", a.file.c_str(), a.frames[0].w, a.frames[0].h);
            else Log("animated paint %s: %zu frames %dx%d, %g a second", a.file.c_str(), a.frames.size(), a.frames[0].w, a.frames[0].h, a.fps);
            g_paints.push_back(std::move(a));
        } while (FindNextFileA(hp, &p));
        FindClose(hp);
    } while (FindNextFileA(hb, &b));
    FindClose(hb);
}

// ---- the faces: render thread only ----
struct Face {
    GLuint id = 0;
    int    w = 0, h = 0, levels = 1, channel = 0;
    laptimer::Orient o = laptimer::TOP_FIRST;
    std::vector<uint8_t> shown;   // the canvas last uploaded, so an unchanged screen costs no upload
    uint64_t nextAt = 0;          // next update due (ms): screens 30 a second, paints ~80
    bool glow = false, glowSeen = false;
    int paint = -1, frame = -1;   // an animated paint: its g_paints index and the frame shown
    bool cpu = false;             // the GPU can't draw into it: whole frames are uploaded instead
    bool bulbs = false;           // preset = lights: small parts, haloed by shells round each bulb
    bool leader = false;          // preset = leader: lit on the race leader's bike only, switched per bike as it is drawn
    bool always = false;          // leader with `when = always`: lit on every bike
    GLuint offId = 0;             // leader: the light unlit, bound instead of id for every other bike
    std::vector<uint8_t> offShown;
};
std::vector<Face> g_faces;

void DropFace(size_t i) {
    if (g_faces[i].offId) glDeleteTextures(1, &g_faces[i].offId);
    g_faces.erase(g_faces.begin() + i);
}

using TexImage2D_t = void(APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
using DeleteTex_t  = void(APIENTRY*)(GLsizei, const GLuint*);
using Swap_t       = BOOL(WINAPI*)(HDC);
TexImage2D_t g_oTexImage2D = nullptr;
DeleteTex_t  g_oDeleteTex = nullptr;
Swap_t       g_oSwap = nullptr;

void OnUpload(GLenum target, GLint level, GLsizei w, GLsizei h, GLenum format, GLenum type, const void* px) {
    if (target != GL_TEXTURE_2D) return;
    const bool candidate = level == 0 && px && type == GL_UNSIGNED_BYTE && w >= 64 && h >= 32;
    if (!candidate && g_faces.empty()) return;
    // The game re-specs a texture with no pixels every frame (mxbikes.exe+0x2316D2) and fills it with
    // glTexSubImage2D; under NVIDIA threaded optimization the glGetIntegerv below drains the driver queue.
    if (level == 0 && !px) return;
    GLint bound = 0;
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &bound);
    if (bound == 0) return;
    if (level > 0) {
        for (Face& f : g_faces)
            if (f.id == (GLuint)bound && level + 1 > f.levels && level < 16) f.levels = level + 1;
        return;
    }
    for (size_t i = 0; i < g_faces.size(); ++i)
        if (g_faces[i].id == (GLuint)bound) { DropFace(i); break; }   // refilled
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
    std::vector<const Image*> firsts;
    for (const PaintAnim& a : g_paints) firsts.push_back(&a.frames[0]);
    Face f;
    f.id = (GLuint)bound, f.w = w, f.h = h, f.o = o, f.channel = channel;
    if (o != laptimer::NOT_A_TIMER && kind == laptimer::K_CUSTOM)
        Log("texture %u (%dx%d) is a frost_custom%d screen", f.id, w, h, channel);
    else if ((f.o = animate::MatchPaint((const uint8_t*)px, w, h, bpp, stride, format == 0x80E1 || format == 0x80E0, firsts, &f.paint)) != laptimer::NOT_A_TIMER)
        f.channel = 0, Log("texture %u (%dx%d) is the animated paint %s", f.id, w, h, g_paints[f.paint].file.c_str());
    else
        return;
    g_faces.push_back(f);
}

void APIENTRY hkTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border,
                           GLenum format, GLenum type, const void* px) {
    OnUpload(target, level, w, h, format, type, px);
    g_oTexImage2D(target, level, ifmt, w, h, border, format, type, px);
}

void APIENTRY hkDeleteTex(GLsizei n, const GLuint* ids) {
    for (GLsizei i = 0; ids && i < n; ++i)
        for (size_t k = 0; k < g_faces.size(); ++k)
            if (g_faces[k].id == ids[i]) {
                const GLuint off = g_faces[k].offId;
                g_faces.erase(g_faces.begin() + k);
                if (off) g_oDeleteTex(1, &off);
                break;
            }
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

// The paint's frames i and i + 1 drawn into the face on the GPU, the second over the first by the
// fraction between them, then its mips made: smooth at any frame rate. The CPU path (Upload) cost
// ~10 ms a frame for a 1024 paint with mips (LtBlit in frostmod measured the same). False = the
// face can't be drawn into (a compressed format): the caller uploads whole frames instead.
static int g_paintUpdates = 0, g_paintGpuN = 0, g_screenUploads = 0;
static double g_paintMs = 0, g_paintGpuMs = 0;   // CPU time in Frame, GPU time from a timer query

bool Crossfade(const Face& f, PaintAnim& a, int i, double frac) {
    static struct {
        void(APIENTRY* genFb)(GLsizei, GLuint*);
        void(APIENTRY* bindFb)(GLenum, GLuint);
        void(APIENTRY* fbTex)(GLenum, GLenum, GLenum, GLuint, GLint);
        GLenum(APIENTRY* status)(GLenum);
        void(APIENTRY* genMip)(GLenum);
        void(APIENTRY* useProgram)(GLuint);
        void(APIENTRY* activeTexture)(GLenum);
        void(APIENTRY* bindSampler)(GLuint, GLuint);   // GL 3.3: may be missing
        void(APIENTRY* genQueries)(GLsizei, GLuint*);
        void(APIENTRY* beginQuery)(GLenum, GLuint);
        void(APIENTRY* endQuery)(GLenum);
        void(APIENTRY* queryiv)(GLuint, GLenum, GLint*);
        void(APIENTRY* query64)(GLuint, GLenum, unsigned long long*);
        GLuint fb, q;
        bool pending;
    } gl = [] {
        auto get = [](const char* n) { void* p = (void*)wglGetProcAddress(n); return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p; };
        decltype(gl) g{};
        g.genFb = (decltype(g.genFb))get("glGenFramebuffers");
        g.bindFb = (decltype(g.bindFb))get("glBindFramebuffer");
        g.fbTex = (decltype(g.fbTex))get("glFramebufferTexture2D");
        g.status = (decltype(g.status))get("glCheckFramebufferStatus");
        g.genMip = (decltype(g.genMip))get("glGenerateMipmap");
        g.useProgram = (decltype(g.useProgram))get("glUseProgram");
        g.activeTexture = (decltype(g.activeTexture))get("glActiveTexture");
        g.bindSampler = (decltype(g.bindSampler))get("glBindSampler");
        g.genQueries = (decltype(g.genQueries))get("glGenQueries");
        g.beginQuery = (decltype(g.beginQuery))get("glBeginQuery");
        g.endQuery = (decltype(g.endQuery))get("glEndQuery");
        g.queryiv = (decltype(g.queryiv))get("glGetQueryObjectiv");
        g.query64 = (decltype(g.query64))get("glGetQueryObjectui64v");
        if (g.genQueries && g.beginQuery && g.endQuery && g.queryiv && g.query64) g.genQueries(1, &g.q);
        if (g.genFb && g.bindFb && g.fbTex && g.status && g.genMip && g.useProgram && g.activeTexture) g.genFb(1, &g.fb);
        return g;
    }();
    if (!gl.fb) return false;
    if (gl.pending) {   // last update's GPU time, read only once ready: never a stall
        GLint ready = 0;
        gl.queryiv(gl.q, 0x8867 /*QUERY_RESULT_AVAILABLE*/, &ready);
        if (ready) {
            unsigned long long ns = 0;
            gl.query64(gl.q, 0x8866 /*QUERY_RESULT*/, &ns);
            g_paintGpuMs += ns / 1e6, ++g_paintGpuN, gl.pending = false;
        }
    }
    const int n = int(a.frames.size());
    if (a.tex.empty()) {
        a.tex.resize(n);
        glGenTextures(n, a.tex.data());
        for (int k = 0; k < n; ++k) {
            glBindTexture(GL_TEXTURE_2D, a.tex[k]);
            // the original: the hooked one would take frame 0 for the paint itself
            g_oTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, a.frames[k].w, a.frames[k].h, 0, GL_RGBA, GL_UNSIGNED_BYTE, a.frames[k].px.data());
            gl.genMip(GL_TEXTURE_2D);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F /*CLAMP_TO_EDGE*/);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
        }
    }
    GLint fbo[2] = {}, prog = 0, sampler = 0;
    glGetIntegerv(0x8CA6 /*DRAW_FRAMEBUFFER_BINDING*/, &fbo[0]);
    glGetIntegerv(0x8CAA /*READ_FRAMEBUFFER_BINDING*/, &fbo[1]);
    glGetIntegerv(0x8B8D /*CURRENT_PROGRAM*/, &prog);
    gl.bindFb(0x8D40 /*FRAMEBUFFER*/, gl.fb);
    gl.fbTex(0x8D40, 0x8CE0 /*COLOR_ATTACHMENT0*/, GL_TEXTURE_2D, f.id, 0);
    const bool ok = gl.status(0x8D40) == 0x8CD5 /*COMPLETE*/;
    if (ok) {
        glPushAttrib(GL_ENABLE_BIT | GL_VIEWPORT_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT | GL_POLYGON_BIT | GL_SCISSOR_BIT | GL_TRANSFORM_BIT);
        for (GLenum m : {GLenum(GL_PROJECTION), GLenum(GL_MODELVIEW), GLenum(GL_TEXTURE)}) glMatrixMode(m), glPushMatrix(), glLoadIdentity();
        gl.useProgram(0);
        for (GLenum u = 1; u < 4; ++u) gl.activeTexture(0x84C0 /*TEXTURE0*/ + u), glDisable(GL_TEXTURE_2D);
        gl.activeTexture(0x84C0);
        if (gl.bindSampler) glGetIntegerv(0x8919 /*SAMPLER_BINDING*/, &sampler), gl.bindSampler(0, 0);
        for (GLenum c : {GLenum(GL_DEPTH_TEST), GLenum(GL_CULL_FACE), GLenum(GL_BLEND), GLenum(GL_ALPHA_TEST), GLenum(GL_SCISSOR_TEST), GLenum(GL_STENCIL_TEST), GLenum(GL_LIGHTING), GLenum(GL_FOG), GLenum(0x8DB9) /*FRAMEBUFFER_SRGB*/})
            glDisable(c);
        glEnable(GL_TEXTURE_2D);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glViewport(0, 0, f.w, f.h);
        // texture row 0 is the image's top; the face's row 0 is the top too unless it is BOTTOM_FIRST
        const float s = f.o == laptimer::BOTTOM_FIRST ? -1.f : 1.f;
        auto quad = [&](GLuint t, float alpha) {
            glBindTexture(GL_TEXTURE_2D, t);
            glColor4f(1, 1, 1, alpha);
            glBegin(GL_QUADS);
            glTexCoord2f(0, 0), glVertex2f(-1, -s);
            glTexCoord2f(1, 0), glVertex2f(1, -s);
            glTexCoord2f(1, 1), glVertex2f(1, s);
            glTexCoord2f(0, 1), glVertex2f(-1, s);
            glEnd();
        };
        const bool timed = gl.q && !gl.pending;
        if (timed) gl.beginQuery(0x88BF /*TIME_ELAPSED*/, gl.q);
        quad(a.tex[i], 1);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        quad(a.tex[(i + 1) % n], float(frac));
        glBindTexture(GL_TEXTURE_2D, f.id);
        gl.genMip(GL_TEXTURE_2D);
        if (timed) gl.endQuery(0x88BF), gl.pending = true;
        if (gl.bindSampler) gl.bindSampler(0, sampler);
        for (GLenum m : {GLenum(GL_TEXTURE), GLenum(GL_MODELVIEW), GLenum(GL_PROJECTION)}) glMatrixMode(m), glPopMatrix();
        glPopAttrib();
        gl.useProgram(prog);
    }
    gl.bindFb(0x8CA9 /*DRAW_FRAMEBUFFER*/, fbo[0]);
    gl.bindFb(0x8CA8 /*READ_FRAMEBUFFER*/, fbo[1]);
    return ok;
}

// ---- glow: a face with glow = on is drawn twice more after the game draws it ----
// The game's shaders light a part from the scene only (gl_FrontMaterial.emission is never read), so
// its own draw stays dark at night and in shade. Over it go the screen's own light, unlit and added,
// and a halo: the part again, shifted round itself by a few cm and read from its blurrier mips.
using DrawElements_t = void(APIENTRY*)(GLenum, GLsizei, GLenum, const void*);
using DrawRange_t    = void(APIENTRY*)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void*);
DrawElements_t g_oDrawElements = nullptr;
DrawRange_t    g_oDrawRange = nullptr;
using DrawRangeBV_t = void(APIENTRY*)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void*, GLint);
DrawRangeBV_t  g_oDrawRangeBV = nullptr;

struct GlowGl {
    GLuint prog = 0;
    GLint halo = -1, gain = -1, lod = -1, shell = -1;
    void(APIENTRY* use)(GLuint) = nullptr;
    void(APIENTRY* activeTexture)(GLenum) = nullptr;
    void(APIENTRY* uniform1f)(GLint, GLfloat) = nullptr;
    void(APIENTRY* uniform3f)(GLint, GLfloat, GLfloat, GLfloat) = nullptr;
} g_glow;

bool GlowInit() {
    auto get = [](const char* n) { void* p = (void*)wglGetProcAddress(n); return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p; };
    using CreateShader_t = GLuint(APIENTRY*)(GLenum);
    using ShaderSource_t = void(APIENTRY*)(GLuint, GLsizei, const char* const*, const GLint*);
    using Uint_t         = void(APIENTRY*)(GLuint);
    using Attach_t       = void(APIENTRY*)(GLuint, GLuint);
    using GetProgramiv_t = void(APIENTRY*)(GLuint, GLenum, GLint*);
    using Uniform_t      = GLint(APIENTRY*)(GLuint, const char*);
    auto createShader = (CreateShader_t)get("glCreateShader");
    auto source = (ShaderSource_t)get("glShaderSource");
    auto compile = (Uint_t)get("glCompileShader");
    auto createProgram = (GLuint(APIENTRY*)())get("glCreateProgram");
    auto attach = (Attach_t)get("glAttachShader");
    auto link = (Uint_t)get("glLinkProgram");
    auto programiv = (GetProgramiv_t)get("glGetProgramiv");
    auto uniform = (Uniform_t)get("glGetUniformLocation");
    g_glow.use = (Uint_t)get("glUseProgram");
    g_glow.activeTexture = (void(APIENTRY*)(GLenum))get("glActiveTexture");
    g_glow.uniform1f = (void(APIENTRY*)(GLint, GLfloat))get("glUniform1f");
    g_glow.uniform3f = (void(APIENTRY*)(GLint, GLfloat, GLfloat, GLfloat))get("glUniform3f");
    if (!createShader || !source || !compile || !createProgram || !attach || !link || !programiv || !uniform ||
        !g_glow.use || !g_glow.activeTexture || !g_glow.uniform1f || !g_glow.uniform3f)
        return false;
    // halo = (direction, radius in m). The shifted copies keep the part's own depth, so whatever is in front of it covers them.
    // shell (m) instead swells the part along its normals and pulls it towards the eye by twice that,
    // so a bulb's light spills over the plastic it lies on; rim fades the shell out at its edges.
    const char* vs =
        "uniform vec3 halo;\n"
        "uniform float shell;\n"
        "varying float rim;\n"
        "void main() {\n"
        "    vec4 eye = gl_ModelViewMatrix * gl_Vertex;\n"
        "    vec3 n = normalize(gl_NormalMatrix * gl_Normal);\n"
        "    eye.xyz += n * shell - normalize(eye.xyz) * shell * 2.0;\n"
        "    gl_Position = shell > 0.0 ? gl_ProjectionMatrix * eye : ftransform();\n"
        "    gl_Position.xy += halo.xy * halo.z * vec2(gl_ProjectionMatrix[0][0], gl_ProjectionMatrix[1][1]);\n"
        "    rim = shell > 0.0 ? abs(dot(n, normalize(eye.xyz))) : 1.0;\n"
        "    gl_TexCoord[0] = gl_MultiTexCoord0;\n"
        "}\n";
    // squared and times the saturation: the dark background and grey or white paint stay unlit,
    // only the coloured light glows
    const char* fs =
        "uniform sampler2D tex;\n"
        "uniform float gain, lod;\n"
        "varying float rim;\n"
        "void main() {\n"
        "    vec3 c = texture2D(tex, gl_TexCoord[0].st, lod).rgb;\n"
        "    float s = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));\n"
        "    gl_FragColor = vec4(c * c * s * gain * rim, 1.0);\n"
        "}\n";
    const GLuint v = createShader(0x8B31 /*GL_VERTEX_SHADER*/), f = createShader(0x8B30 /*GL_FRAGMENT_SHADER*/);
    source(v, 1, &vs, nullptr), compile(v);
    source(f, 1, &fs, nullptr), compile(f);
    const GLuint prog = createProgram();
    attach(prog, v), attach(prog, f), link(prog);
    GLint ok = 0;
    programiv(prog, 0x8B82 /*GL_LINK_STATUS*/, &ok);
    if (!ok) return false;
    g_glow.halo = uniform(prog, "halo"), g_glow.gain = uniform(prog, "gain"), g_glow.lod = uniform(prog, "lod");
    g_glow.shell = uniform(prog, "shell");
    g_glow.prog = prog;
    return true;
}

// The glowing face on texture unit 0 (where the game binds a part's colour), if one is.
// A scene is ~2000 draws and asking GL for the bound texture costs on each. So one frame in 2 s
// asks on every draw and keeps the index counts the glowing parts drew with; the frames between
// ask only on draws of those counts. A bike that comes on track starts glowing within 2 s.
std::vector<GLsizei> g_glowCounts;
bool g_glowSurvey = true;
bool g_overhaul = false;   // Graphics Overhaul's plugin is in the game
int g_halos = 0;           // parts given a halo this frame

// A face whose draws the hooks act on: it glows, or it is a leader light (switched per bike).
bool Hooked(const Face& f) { return (f.glow && !g_glowOff) || f.leader; }

Face* GlowBound(GLsizei count) {
    if (!g_glow.prog) return nullptr;
    if (!g_glowSurvey && std::find(g_glowCounts.begin(), g_glowCounts.end(), count) == g_glowCounts.end()) return nullptr;
    bool any = false;
    for (const Face& f : g_faces) any |= Hooked(f);
    if (!any) return nullptr;
    GLint unit = 0, tex = 0;
    glGetIntegerv(0x84E0 /*GL_ACTIVE_TEXTURE*/, &unit);
    if (unit != 0x84C0) g_glow.activeTexture(0x84C0 /*GL_TEXTURE0*/);
    glGetIntegerv(0x8069 /*GL_TEXTURE_BINDING_2D*/, &tex);
    if (unit != 0x84C0) g_glow.activeTexture(unit);
    for (Face& f : g_faces)
        if (Hooked(f) && f.id == (GLuint)tex) {
            if (g_glowSurvey && std::find(g_glowCounts.begin(), g_glowCounts.end(), count) == g_glowCounts.end())
                g_glowCounts.push_back(count);
            return &f;
        }
    return nullptr;
}

template <class Draw> void Glow(Face& f, Draw draw) {
    if (!f.glowSeen) {
        f.glowSeen = true;
        GLint prog = 0, fbo = 0;
        glGetIntegerv(0x8B8D /*GL_CURRENT_PROGRAM*/, &prog);
        glGetIntegerv(0x8CA6 /*GL_DRAW_FRAMEBUFFER_BINDING*/, &fbo);
        Log("frost_custom%d glows: drawn by program %d into framebuffer %d", f.channel, prog, fbo);
    }
    // The few states changed, put back by hand: glPushAttrib costs more than all of them.
    GLint prog = 0, src = 0, dst = 0, depthFunc = 0;
    GLboolean blend = 0, alphaTest = 0, depthMask = 0;
    float mv[16];
    glGetIntegerv(0x8B8D /*GL_CURRENT_PROGRAM*/, &prog);
    glGetIntegerv(GL_BLEND_SRC, &src);
    glGetIntegerv(GL_BLEND_DST, &dst);
    glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    glGetBooleanv(GL_BLEND, &blend);
    glGetBooleanv(GL_ALPHA_TEST, &alphaTest);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_ALPHA_TEST);
    g_glow.use(g_glow.prog);
    g_glow.uniform3f(g_glow.halo, 0, 0, 0);
    g_glow.uniform1f(g_glow.shell, 0);
    // Graphics Overhaul draws the scene into its own HDR target and blooms what is over 1.0 there:
    // with it, the part's light goes in strong enough to bloom and the halo is left to its bloom.
    g_glow.uniform1f(g_glow.gain, g_overhaul ? 3.5f : f.bulbs ? 2.4f : 1.5f);   // a bulb burns bright at its core, its colour still showing
    g_glow.uniform1f(g_glow.lod, 0);
    draw();
    // A halo costs 16 draws: only parts within 8 m get one, and only the first 8 of a frame
    // (about two bikes), which keeps a full gate of glowing bikes under 0.5 ms
    const bool nearby = mv[12] * mv[12] + mv[13] * mv[13] + mv[14] * mv[14] < 8.0f * 8.0f && g_halos < 8;
    g_halos += nearby;
    // A bulb is ~2 cm across: shifted copies of it read as stamps, shells round it as a soft glow,
    // kept tight so the glass's shape and colour still show through.
    // Past 2.5 m the shells grow with distance, so from the chase cam a bulb still reads as a light.
    const float shell[] = {0.003f, 0.008f, 0.014f}, shellGain[] = {0.7f, 0.4f, 0.2f};
    const float away = (std::max)(1.0f, std::sqrt(mv[12] * mv[12] + mv[13] * mv[13] + mv[14] * mv[14]) / 2.5f);
    for (int r = 0; r < 3 && nearby && !g_overhaul && f.bulbs; ++r) {
        g_glow.uniform1f(g_glow.gain, shellGain[r]);
        g_glow.uniform1f(g_glow.shell, shell[r] * away);
        draw();
    }
    g_glow.uniform1f(g_glow.shell, 0);
    // From blurred mips, so a shifted copy is a soft glow and not a second, ghosted picture
    const float radius[] = {0.01f, 0.03f}, gain[] = {0.6f, 0.45f}, lod[] = {2.0f, 4.0f};
    for (int r = 0; r < 2 && nearby && !g_overhaul && !f.bulbs; ++r) {
        g_glow.uniform1f(g_glow.gain, gain[r]);
        g_glow.uniform1f(g_glow.lod, lod[r]);
        for (int k = 0; k < 8; ++k) {
            const float a = k * 0.785398f + r * 0.392699f;
            g_glow.uniform3f(g_glow.halo, std::cos(a), std::sin(a), radius[r]);
            draw();
        }
    }
    g_glow.use(prog);
    if (!blend) glDisable(GL_BLEND);
    glBlendFunc(src, dst);
    glDepthMask(depthMask);
    glDepthFunc(depthFunc);
    if (alphaTest) glEnable(GL_ALPHA_TEST);
}

// ---- leader lights: one texture for every bike of the model, so each bike's light is switched as it
// is drawn. Each draw's place in the camera's space is kept; at the swap they are matched to the
// riders (animate::MatchLights), and the next frame's draws take the verdict of the light drawn
// nearest them. A light lit on no bike draws its unlit copy (Face::offId) instead.
struct Sight { int ch; animate::V3 eye; bool lit; int num; int area; };   // area: the viewport's, to tell the main view from shadow maps
std::vector<Sight> g_sights, g_lastSights;   // this frame's leader lights as drawn; last frame's, judged
bool g_leaderGate = false;                    // the draws are hooked: lights are switched bike by bike

bool LeaderLit(const Face& f) {
    float mv[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    const animate::V3 e{mv[12], mv[13], mv[14]};
    bool lit = false;
    float best = 1e9f;
    const float tol = (std::max)(1.0f, 0.1f * animate::Dist(e, animate::V3{}));
    for (const Sight& s : g_lastSights) {
        const float d = animate::Dist(s.eye, e);
        if (s.ch == f.channel && d < tol && d < best) best = d, lit = s.lit;
    }
    GLint vp[4] = {};
    glGetIntegerv(GL_VIEWPORT, vp);
    if (g_sights.size() < 64) g_sights.push_back({f.channel, e, false, -1, vp[2] * vp[3]});
    return lit;
}

void BindUnit0(GLuint tex) {
    GLint unit = 0;
    glGetIntegerv(0x84E0 /*GL_ACTIVE_TEXTURE*/, &unit);
    if (unit != 0x84C0) g_glow.activeTexture(0x84C0);
    glBindTexture(GL_TEXTURE_2D, tex);
    if (unit != 0x84C0) g_glow.activeTexture(unit);
}

template <class Draw> void Drawn(GLsizei n, Draw draw) {
    Face* f = GlowBound(n);
    if (!f) return draw();
    const bool off = f->leader && !f->always && f->offId && !LeaderLit(*f);
    if (off) BindUnit0(f->offId);
    draw();
    if (off) return BindUnit0(f->id);   // an unlit lens: no glow either
    if (f->glow && !g_glowOff) Glow(*f, draw);
}

void APIENTRY hkDrawElements(GLenum mode, GLsizei n, GLenum type, const void* idx) {
    Drawn(n, [&] { g_oDrawElements(mode, n, type, idx); });
}

void APIENTRY hkDrawRange(GLenum mode, GLuint lo, GLuint hi, GLsizei n, GLenum type, const void* idx) {
    Drawn(n, [&] { g_oDrawRange(mode, lo, hi, n, type, idx); });
}

void APIENTRY hkDrawRangeBV(GLenum mode, GLuint lo, GLuint hi, GLsizei n, GLenum type, const void* idx, GLint base) {
    Drawn(n, [&] { g_oDrawRangeBV(mode, lo, hi, n, type, idx, base); });
}

// The leader light's unlit copy, the face's size, with its mips.
void UploadOff(Face& f, const Image& canvas) {
    using GenMip_t = void(APIENTRY*)(GLenum);
    static GenMip_t genMip = [] {
        auto p = (GenMip_t)wglGetProcAddress("glGenerateMipmap");
        return reinterpret_cast<uintptr_t>(p) <= 3 ? nullptr : p;
    }();
    if (!f.offId) {
        glGenTextures(1, &f.offId);
        glBindTexture(GL_TEXTURE_2D, f.offId);
        g_oTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, f.w, f.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, genMip ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    Face o = f;
    o.id = f.offId, o.levels = 1;
    Upload(o, canvas);
    if (genMip) genMip(GL_TEXTURE_2D);
}

// The three draw calls the game imports. The extensions only come from a live context: hooked at the
// first frame, with the glow shader.
void HookDraws() {
    if (!GlowInit()) { Log("glow off: no GLSL program"); return; }
    struct H { const char* n; void* t; void* d; void** o; };
    const H hs[] = {{"glDrawElements", (void*)GetProcAddress(GetModuleHandleA("opengl32.dll"), "glDrawElements"),
                     (void*)&hkDrawElements, (void**)&g_oDrawElements},
                    {"glDrawRangeElementsEXT", (void*)wglGetProcAddress("glDrawRangeElementsEXT"),
                     (void*)&hkDrawRange, (void**)&g_oDrawRange},
                    {"glDrawRangeElementsBaseVertex", (void*)wglGetProcAddress("glDrawRangeElementsBaseVertex"),
                     (void*)&hkDrawRangeBV, (void**)&g_oDrawRangeBV}};
    for (const H& h : hs)
        if (reinterpret_cast<uintptr_t>(h.t) <= 3 || MH_CreateHook(h.t, h.d, h.o) != MH_OK || MH_EnableHook(h.t) != MH_OK) {
            Log("glow off: %s could not be hooked", h.n);
            return;
        }
    g_leaderGate = true;
    Log("glow on: \\ turns it off and on");
}

// FrostMod takes this name in every game it runs in (src/frostmod.cpp, ClaimProcess).
bool FrostModHere() {
    char name[64];
    sprintf_s(name, "Local\\FrostModActive-%lu", GetCurrentProcessId());
    HANDLE h = OpenMutexA(SYNCHRONIZE, FALSE, name);
    if (h) CloseHandle(h);
    return h != nullptr;
}

// With FrostMod in the game, the channels MXB App is drawing right now: FrostMod shows those, so
// this plugin leaves them alone until the app stops. Without FrostMod nobody shows the app's
// frames, so every channel stays ours. The block is only read, never made or written.
animate::Writers g_writers;
const uint8_t* Block(uint64_t now) {
    static bool frostmod = false;
    static const uint8_t* view = nullptr;
    static uint64_t nextTry = 0;
    if (view || now < nextTry) return view;
    nextTry = now + 2000;
    if (!frostmod && !(frostmod = FrostModHere())) return nullptr;
    HANDLE map = OpenFileMappingA(FILE_MAP_READ, FALSE, displayfeed::kMappingName);
    if (!map) return nullptr;
    const auto* v = (const uint8_t*)MapViewOfFile(map, FILE_MAP_READ, 0, 0, displayfeed::kBytes);
    CloseHandle(map);   // the view keeps the block
    if (v && displayfeed::Valid(v, displayfeed::kBytes)) {
        Log("FrostMod and MXB App's screens are in this game: a channel the app draws is left to it");
        return view = v;
    }
    if (v) UnmapViewOfFile(v);
    return nullptr;
}

static double g_topKmh = 0;

// Render thread only: what Frame worked from this frame, which the menu shows and changes.
Packs g_packs = std::make_shared<std::vector<animate::Pack>>();
std::string g_pickBike, g_pick[laptimer::kChannels + 1];   // each screen's pick for g_pickBike
animate::Values g_shown;                                     // this frame's values, for the menu's previews
animate::Config g_shownCfg;
std::atomic<bool> g_paintsOn{true};
bool g_updateOn = true;

// The model's own screen first (nullptr) if its animate.ini names the channel, then the packs for
// it. A screen with neither is another model's (a helmet, gear): it is left alone.
std::vector<const animate::Pack*> Choices(int ch, const animate::Config& cfg, const std::string& bike) {
    std::vector<const animate::Pack*> c;
    if (cfg.on[ch]) c.push_back(nullptr);
    for (const animate::Pack& p : *g_packs)
        if (p.fits(bike, ch)) c.push_back(&p);
    return c;
}

void Pick(int ch, const animate::Pack* p, int i, size_t n) {
    g_pick[ch] = p ? p->folder : "";
    ChoiceSave(g_pickBike + "|" + std::to_string(ch), g_pick[ch]);
    Log("frost_custom%d: %s (%d of %zu)", ch, p ? p->name.c_str() : "the model's own screen", i + 1, n);
}

void Frame() {
    g_halos = 0;
    static int frames = 0;
    static uint64_t rateFrom = GetTickCount64();
    ++frames;
    if (GetTickCount64() - rateFrom >= 10000) {
        const double s = (GetTickCount64() - rateFrom) / 1000.0;
        Log("game %.0f fps, animated paint %.0f updates a second, %.3f ms CPU + %.3f ms GPU each, screens %.0f uploads a second, top speed %.0f km/h", frames / s, g_paintUpdates / s,
            g_paintUpdates ? g_paintMs / g_paintUpdates : 0.0, g_paintGpuN ? g_paintGpuMs / g_paintGpuN : 0.0, g_screenUploads / s, g_topKmh);
        rateFrom = GetTickCount64(), frames = 0, g_paintUpdates = 0, g_paintMs = 0, g_paintGpuN = 0, g_paintGpuMs = 0, g_screenUploads = 0, g_topKmh = 0;
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);   // before the early return: the stock-paint run logs its speed too
        g_topKmh = (std::max)(g_topKmh, double(g_tele.speed) * 3.6);
    }
    if (g_faces.empty() && !animate_menu::open) return;   // the menu shows the packs even on a bike with no screen
    static bool drawsHooked = false;
    if (!drawsHooked) drawsHooked = true, HookDraws();
    static uint64_t nextSurvey = 0;
    if ((g_glowSurvey = GetTickCount64() >= nextSurvey)) {
        nextSurvey = GetTickCount64() + 2000, g_glowCounts.clear();
        g_overhaul = GetModuleHandleA("overhaul64.dlo") != nullptr;
    }
    static bool glowOff = false;
    if (g_glowOff != glowOff) Log((glowOff = g_glowOff) ? "glow off" : "glow on");
    const uint64_t now = GetTickCount64();
    animate::Race race;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        race = g_race;
    }
    {   // the leader lights drawn this frame: whose bike each is on, and so whether the next frame lights it
        // only the draws into the main view (the largest viewport): a shadow map's matrices are not the camera's
        int area = 0;
        for (const Sight& s : g_sights) area = (std::max)(area, s.area);
        std::vector<animate::V3> eye;
        std::vector<size_t> at;
        for (size_t k = 0; k < g_sights.size(); ++k)
            if (g_sights[k].area == area) eye.push_back(g_sights[k].eye), at.push_back(k);
        const std::vector<int> who = animate::MatchLights(eye, race);
        const int lead = race.leader();
        for (size_t j = 0; j < at.size(); ++j) g_sights[at[j]].num = who[j], g_sights[at[j]].lit = lead >= 0 && who[j] == lead;
        static uint64_t nextLog = 0;
        if (now >= nextLog && (!g_sights.empty() || animate::IsRace(race.session))) {
            nextLog = now + 2000;
            std::string seen;
            for (const Sight& s : g_sights) {
                if (s.area != area) continue;
                char b[96];
                sprintf_s(b, " %s%s(%.1f m)", s.num >= 0 ? ("#" + std::to_string(s.num)).c_str() : "?", s.lit ? " LIT" : " off",
                          animate::Dist(s.eye, animate::V3{}));
                seen += b;
            }
            Log("leader: session %d, P1 #%d, me #%d of %zu riders; lights drawn %zu:%s", race.session, lead, race.me,
                race.where.size(), g_sights.size(), seen.c_str());
        }
        g_lastSights.swap(g_sights);
        g_sights.clear();
    }
    if (const uint8_t* block = Block(now))
        for (int ch = 1; ch <= displayfeed::kChannels; ++ch) g_writers.observe(ch, displayfeed::Seq(block, ch), now);
    // Off an event (the menus, the bike preview) the game names no bike: the profile's bike stands in,
    // so its screens and glow play there too, on idle values. The stand shows the bike [bike] names for
    // the profile's class; bikeid can lag it (naming a 250 while the class's 450 stands there).
    static uint64_t nextBike = 0;
    if (!g_inEvent && now >= nextBike) {
        nextBike = now + 2000;
        const std::string profile = ProfileIni();
        const size_t at = profile.find("[bike]");
        std::string b = at == std::string::npos ? "" : IniValue(profile.substr(at, profile.find("\n[", at) - at), IniValue(profile, "class").c_str());
        if (b.empty()) b = IniValue(profile, "bikeid");
        bool other;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            other = !b.empty() && b != g_bike;
        }
        if (other) {
            LoadConfig(b);
            const std::string number = RaceNumber();
            std::lock_guard<std::mutex> lk(g_mu);
            g_bike = b, g_tele.number = number;
        }
    }
    animate::Config cfg;
    animate::Values v;
    std::string bike;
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
        bike = g_bike;
    }
    animate::Standing(race, v);
    {
        static bool wasLeader = false;
        if (v.leader != wasLeader) Log((wasLeader = v.leader) ? "leader: we lead (P1 of %d)" : "leader: we no longer lead (P%d of %d)", v.leader ? v.of : v.pos, v.of);
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    v.hour = t.wHour, v.minute = t.wMinute;
    v.t = double(now % 86400000ull) / 1000.0;
    static int lastGear = 0;
    static double shiftAt = -1e9;
    if (v.gear != lastGear) lastGear = v.gear, shiftAt = v.t;
    v.shiftAt = shiftAt;
    {   // the rpm lights' chase runs on at 3 to 30 bulbs a second with the revs
        static uint64_t last = now;
        static double chase = 0;
        const double f = v.redline > 0 ? std::fmin(std::fmax(double(v.rpm) / v.redline, 0), 1) : 0;
        chase += (now - last) / 1000.0 * (3 + 27 * f), last = now;
        v.chase = chase;
    }

    // The packs, read again whenever a file under packs\ changes; each screen's pick per bike.
    static uint64_t stamp = 1, nextScan = 0;
    if (now >= nextScan) {
        nextScan = now + 2000;
        const uint64_t s = PacksStamp();
        if (s != stamp) stamp = s, g_packs = ScanPacks();
    }
    if (bike != g_pickBike) {
        g_pickBike = bike;
        for (int ch = 1; ch <= laptimer::kChannels; ++ch) g_pick[ch] = ChoiceRead(bike + "|" + std::to_string(ch));
    }
    g_shown = v, g_shownCfg = cfg;
    g_shown.lit = true;   // the menu previews show a leader light on
    auto choices = [&](int ch) { return Choices(ch, cfg, bike); };
    if (const int step = g_step.exchange(0)) {
        bool done[laptimer::kChannels + 1] = {};
        for (const Face& f : g_faces) {
            if (done[f.channel]) continue;
            done[f.channel] = true;
            const auto c = choices(f.channel);
            if (c.size() < 2) continue;
            int i = 0;
            for (size_t k = 0; k < c.size(); ++k)
                if (c[k] && c[k]->folder == g_pick[f.channel]) i = int(k);
            i = ((i + step) % int(c.size()) + int(c.size())) % int(c.size());
            Pick(f.channel, c[i], i, c.size());
        }
    }

    LARGE_INTEGER qpc, qfq;
    QueryPerformanceCounter(&qpc);
    QueryPerformanceFrequency(&qfq);
    static LONGLONG last = qpc.QuadPart;
    const double dt = double(qpc.QuadPart - last) / double(qfq.QuadPart);
    last = qpc.QuadPart;
    std::vector<bool> onBike(g_paints.size());
    for (const Face& f : g_faces)
        if (f.paint >= 0) onBike[f.paint] = true;
    const bool paintsOn = g_paintsOn;
    for (size_t i = 0; i < g_paints.size(); ++i) {
        PaintAnim& a = g_paints[i];
        a.fresh = nullptr;
        if (!paintsOn) continue;
        if (a.lottie) {
            if (!onBike[i]) continue;   // each renders on its own thread: a bike's dozen colourways would all run
            a.lottieDt += dt;
            const uint64_t ms = uint64_t(qpc.QuadPart * 1000 / qfq.QuadPart);
            if (ms < a.lottieAt) continue;
            a.lottieAt = ms + 12;
            lottie::Advance(*a.lottie, a.lottieDt, (std::max)(0.0, double(v.speed)) * 3.6, v.redline > 0 ? double(v.rpm) / v.redline : 0.0);
            a.lottieDt = 0;
            if ((a.fresh = lottie::Take(*a.lottie))) ++a.freshAt;
            continue;
        }
        const double k = a.drive == 1 ? 1 + 1.5 * v.rpm / (std::max)(1.0, double(v.redline)) : a.drive == 2 ? 1 + v.speed / 15.0 : 1.0;
        a.phase = std::fmod(a.phase + dt * a.fps * k, double(a.frames.size()));
    }

    static Image canvas;
    bool bound = false;
    auto begin = [&] {
        if (bound) return true;
        GLint pbo = 0;   // the game has an unpack buffer bound: try next frame
        glGetIntegerv(0x88EF /*GL_PIXEL_UNPACK_BUFFER_BINDING*/, &pbo);
        if (pbo) return false;
        bound = true;
        glPushAttrib(GL_TEXTURE_BIT);
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_FALSE);
        glPixelStorei(GL_UNPACK_LSB_FIRST, GL_FALSE);
        return true;
    };
    for (Face& f : g_faces) {
        f.glow = false;
        if (f.paint >= 0) {
            PaintAnim& a = g_paints[f.paint];
            constexpr int kStill = -2;   // f.frame: animated paints are off and the first frame is in the texture
            if (!paintsOn) {
                if (f.frame == kStill) continue;
                if (!begin()) return;
                if (a.lottie && !a.tex.empty()) {   // the Lottie's last frame is in tex[0]: the still goes back in
                    glBindTexture(GL_TEXTURE_2D, a.tex[0]);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, a.frames[0].w, a.frames[0].h, GL_RGBA, GL_UNSIGNED_BYTE, a.frames[0].px.data());
                    a.texAt = -1;
                }
                if (!f.cpu && !Crossfade(f, a, 0, 0.0)) f.cpu = true;
                if (f.cpu) Upload(f, a.frames[0]);
                f.frame = kStill;
                continue;
            }
            if (f.frame == kStill) f.frame = -1;
            if (a.lottie) {
                const uint8_t* px = a.fresh;
                if (!px || !begin()) continue;
                LARGE_INTEGER t0, t1;
                QueryPerformanceCounter(&t0);
                // Into the paint's own texture once (same layout as the still), then drawn into each face
                // with its mips on the GPU; the CPU path re-orients and uploads 4 MB a face.
                if (!f.cpu && !a.tex.empty() && a.texAt != a.freshAt) {
                    glBindTexture(GL_TEXTURE_2D, a.tex[0]);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, a.frames[0].w, a.frames[0].h, GL_RGBA, GL_UNSIGNED_BYTE, px);
                    a.texAt = a.freshAt;
                }
                if (!f.cpu && !Crossfade(f, a, 0, 0.0)) f.cpu = true, Log("texture %u: no GPU draw into it, whole frames uploaded", f.id);
                if (f.cpu) {
                    static Image frame;
                    frame.w = a.frames[0].w, frame.h = a.frames[0].h;
                    frame.px.assign(px, px + size_t(frame.w) * frame.h * 4);
                    Upload(f, frame);
                }
                QueryPerformanceCounter(&t1);
                g_paintMs += double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(qfq.QuadPart);
                ++g_paintUpdates;
                continue;
            }
            const int n = int(a.frames.size()), i = int(a.phase) % n;
            if (f.cpu && i == f.frame) continue;
            // every frame up to ~80 fps, every 2nd or 3rd above: smooth, and a 180 fps game doesn't pay three times
            const uint64_t ms = uint64_t(qpc.QuadPart * 1000 / qfq.QuadPart);
            if (!f.cpu && ms < f.nextAt) continue;
            f.nextAt = ms + 12;
            if (!begin()) return;
            LARGE_INTEGER t0, t1;
            QueryPerformanceCounter(&t0);
            if (!f.cpu && !Crossfade(f, a, i, a.phase - std::floor(a.phase)))
                f.cpu = true, Log("texture %u: no GPU draw into it, whole frames uploaded", f.id);
            if (f.cpu) Upload(f, a.frames[i]), f.frame = i;
            QueryPerformanceCounter(&t1);
            g_paintMs += double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(qfq.QuadPart);
            ++g_paintUpdates;
            continue;
        }
        if (g_writers.live(f.channel, now)) {
            if (!f.shown.empty()) Log("frost_custom%d: MXB App draws it now, Animate steps aside", f.channel);
            f.shown.clear();   // drawn again as soon as the app stops
            continue;
        }
        const auto c = choices(f.channel);
        if (c.empty()) continue;
        const animate::Pack* chosen = c[0];
        for (const animate::Pack* p : c)
            if (p && p->folder == g_pick[f.channel]) chosen = p;
        const animate::Spec& spec = chosen ? chosen->spec : cfg.spec[f.channel];
        f.glow = spec.glow, f.bulbs = spec.preset == animate::P_LIGHTS;
        f.leader = spec.preset == animate::P_LEADER, f.always = spec.always;
        // a leader light: on in the texture (each bike that doesn't lead is drawn with its unlit copy),
        // or, with the draws not hooked, on only while we lead
        v.lit = f.leader && (g_leaderGate || spec.always || v.leader);
        if (spec.animated()) {
            if (now < f.nextAt) continue;
            f.nextAt = (std::max)(f.nextAt + (f.bulbs ? 16 : 33), now);   // due times step from the last one: lateness doesn't add up; bulbs step at 60 a second, clear of 30
        }
        if (f.leader && g_leaderGate) {
            static Image off;
            animate::Values dark = v;
            dark.lit = false;
            animate::Draw(off, spec, dark);
            if (off.px != f.offShown) {
                if (!begin()) return;
                UploadOff(f, off);
                f.offShown = off.px;
                Log("frost_custom%d is a leader light: lit on the race leader's bike only%s", f.channel, spec.always ? " (when = always: on every bike)" : "");
            }
        }
        if (chosen) animate::DrawPack(canvas, *chosen, v, now / 1000.0);
        else animate::Draw(canvas, cfg.spec[f.channel], v);
        if (canvas.px == f.shown) continue;
        if (!begin()) return;
        Upload(f, canvas);
        ++g_screenUploads;
        f.shown = canvas.px;
    }
    if (bound) {
        glPopClientAttrib();
        glPopAttrib();
    }
}

// A screen's choice drawn into its own texture for the menu, every 50 ms while it is open.
GLuint Preview(int ch, const animate::Pack* p, bool redraw) {
    struct Tex { int ch; std::string folder; GLuint id; int w, h; };
    static std::vector<Tex> all;
    const std::string folder = p ? p->folder : "";
    Tex* t = nullptr;
    for (Tex& x : all)
        if (x.ch == ch && x.folder == folder) t = &x;
    if (t && !redraw) return t->id;
    if (!t) {
        all.push_back({ch, folder, 0, 0, 0});
        t = &all.back();
        glGenTextures(1, &t->id);
    }
    static Image canvas;
    if (p) animate::DrawPack(canvas, *p, g_shown, GetTickCount64() / 1000.0);
    else animate::Draw(canvas, g_shownCfg.spec[ch], g_shown);
    glBindTexture(GL_TEXTURE_2D, t->id);
    if (canvas.w == t->w && canvas.h == t->h) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, canvas.w, canvas.h, GL_RGBA, GL_UNSIGNED_BYTE, canvas.px.data());
        return t->id;
    }
    t->w = canvas.w, t->h = canvas.h;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F /*CLAMP_TO_EDGE*/);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
    // the original: the hooked one would weigh the preview up as a screen or a paint
    g_oTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, canvas.w, canvas.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, canvas.px.data());
    return t->id;
}

// [plugin] in the animate.ini beside this plugin; WritePrivateProfileString leaves a creator's [channel] sections as they are.
void SavePlugin(const char* key, bool on) {
    WritePrivateProfileStringA("plugin", key, on ? "on" : "off", (g_dir + "animate.ini").c_str());
    Log("menu: %s = %s", key, on ? "on" : "off");
}

// The menu (Home): each screen's face with live previews, then animated paints, glow and updates.
void Panel(int, int height, float scale) {
    using namespace animate_menu;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float panelW = 440 * scale;
    // left, middle: Spectra's panel is on the right and the game's and FrostMod's lines are top left
    ImGui::SetNextWindowPos(ImVec2(20 * scale, height * 0.5f), 0, ImVec2(0, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(panelW, 0), ImVec2(panelW, height - 40 * scale));
    ImGui::Begin("Animate##animate_menu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);
    Glass();
    ImGui::PushFont(title);
    ImGui::TextUnformatted("Animate");
    ImGui::PopFont();
    const ImVec2 titleAt = ImGui::GetItemRectMin(), titleSize = ImGui::GetItemRectSize();
    const float versionW = ImGui::CalcTextSize(ANIMATE_VERSION).x;
    ImGui::SetCursorScreenPos(ImVec2(titleAt.x + ImGui::GetContentRegionAvail().x - versionW,
                                     titleAt.y + (titleSize.y - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextDisabled(ANIMATE_VERSION);
    auto group = [&](const char* text) {
        ImGui::Dummy(ImVec2(0, 6 * scale));
        ImGui::PushFont(heading);
        ImGui::TextDisabled("%s", text);
        ImGui::PopFont();
    };
    auto note = [&](const char* text) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", text);
        ImGui::PopTextWrapPos();
    };

    static uint64_t drawnAt = 0;
    const uint64_t now = GetTickCount64();
    const bool redraw = now - drawnAt >= 50;
    if (redraw) drawnAt = now;
    std::vector<int> screens;
    for (int ch = 1; ch <= laptimer::kChannels; ++ch)
        if (!Choices(ch, g_shownCfg, g_pickBike).empty()) screens.push_back(ch);
    if (screens.empty()) {
        group("Watch face");
        note("No watch faces installed. They go in plugins\\animate\\packs.");
    }
    for (int ch : screens) {
        char name[32];
        sprintf_s(name, screens.size() > 1 ? "Screen %d" : "Watch face", ch);
        group(name);
        const auto c = Choices(ch, g_shownCfg, g_pickBike);
        int chosen = 0;
        for (size_t k = 0; k < c.size(); ++k)
            if (c[k] && c[k]->folder == g_pick[ch]) chosen = int(k);
        const int cols = (std::min)(int(c.size()), 4);
        const float tileW = (ImGui::GetContentRegionAvail().x - style.ItemSpacing.x * 3) / 4, tileH = tileW * 256 / 232;
        const float pad = 5 * scale, rounding = 12 * scale;
        for (size_t k = 0; k < c.size(); ++k) {
            if (k % cols) ImGui::SameLine();
            ImGui::PushID(int(ch * 100 + k));
            if (ImGui::InvisibleButton("face", ImVec2(tileW, tileH)) && int(k) != chosen) Pick(ch, c[k], int(k), c.size()), chosen = int(k);
            const bool hovered = ImGui::IsItemHovered();
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            if (int(k) == chosen) LitRim(a, b, rounding);
            else dl->AddRect(a, b, IM_COL32(255, 255, 255, hovered ? 70 : 22), rounding, 0, 1.0f);
            // the face at its own shape, centred in the tile
            const animate::Spec& spec = c[k] ? c[k]->spec : g_shownCfg.spec[ch];
            const float fit = (std::min)((tileW - pad * 2) / spec.width(), (tileH - pad * 2) / spec.height());
            const ImVec2 mid((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), half(spec.width() * fit * 0.5f, spec.height() * fit * 0.5f);
            dl->AddImageRounded((ImTextureID)(intptr_t)Preview(ch, c[k], redraw), ImVec2(mid.x - half.x, mid.y - half.y),
                                ImVec2(mid.x + half.x, mid.y + half.y), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rounding - pad);
            if (hovered) ImGui::SetTooltip("%s", c[k] ? c[k]->name.c_str() : "The model's own screen");
            ImGui::PopID();
        }
        const animate::Pack* p = c[chosen];
        ImGui::TextUnformatted(p ? p->name.c_str() : "The model's own screen");
        if (p && !p->author.empty()) ImGui::SameLine(), ImGui::TextDisabled("by %s", p->author.c_str());
        bool shown = false;
        for (const Face& f : g_faces) shown |= f.channel == ch && f.paint < 0;
        if (!shown) note("This bike has no screen for it. The face shows on a bike or gear that has one.");
    }

    auto row = [&](const char* label, bool* v) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight());
        ImGui::PushID(label);
        const bool changed = Switch("##on", v);
        ImGui::PopID();
        return changed;
    };
    group("Paints");
    bool paints = g_paintsOn, glow = !g_glowOff;
    if (row("Animated paints", &paints)) g_paintsOn = paints, SavePlugin("paints", paints);
    if (row("Screen glow", &glow)) g_glowOff = !glow;
    group("Updates");
    if (row("Update at game start", &g_updateOn)) SavePlugin("update", g_updateOn);
    ImGui::Dummy(ImVec2(0, 4 * scale));
    note("Home closes this menu.  ] and [ switch faces, \\ the glow.");
    ImGui::End();
}

BOOL WINAPI hkSwap(HDC dc) {
    Frame();
    animate_menu::Frame(dc, Panel);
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
    HookKeys();
    return MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
}

// Riders have no MXB App to keep this file current, so it does it itself, off the game's threads: a
// newer release's animate.dlo, signed by Creste LLC, takes this file's place and loads at the next
// game start. Releases come from Frostn1/animate, tagged animate-vX.Y.Z: Animate's own version line,
// apart from FrostMod's. The asset name is fixed; the file it replaces is whatever the rider called this one.
DWORD WINAPI Update(LPVOID) {
    const std::string body = selfupdate::HttpsGet(selfupdate::kApiHost, L"/repos/Frostn1/animate/releases/latest");
    const std::string tag = selfupdate::JsonString(body, "tag_name");
    if (tag.empty()) return Log("update: no release info (offline?)"), 0;
    if (!animate::NewerRelease(tag, ANIMATE_VERSION)) return Log("update: up to date (latest release %s)", tag.c_str()), 0;
    const std::string url = selfupdate::FindAssetUrl(body, "animate.dlo");
    if (url.empty()) return Log("update: release %s has no animate.dlo", tag.c_str()), 0;
    const std::string fresh = g_self + ".new";
    Log("update: %s is out, downloading %s", tag.c_str(), url.c_str());
    if (!selfupdate::DownloadToFile(url, fresh)) return Log("update: download failed (only https from GitHub's release hosts is fetched)"), 0;
    wchar_t wfresh[MAX_PATH * 2] = {0};   // g_self is ANSI (GetModuleFileNameA)
    MultiByteToWideChar(CP_ACP, 0, fresh.c_str(), -1, wfresh, MAX_PATH * 2 - 1);
    if (!updatetrust::SignedBy(wfresh)) {
        DeleteFileA(fresh.c_str());
        return Log("update: the download is not signed by Creste LLC: deleted, nothing changed"), 0;
    }
    if (!selfupdate::Swap(g_self, fresh)) {
        const DWORD err = GetLastError();
        DeleteFileA(fresh.c_str());
        return Log("update: could not put it in place of %s (error %lu), nothing changed", g_self.c_str(), err), 0;
    }
    Log("update: %s installed, it loads at the next game start", tag.c_str());
    return 0;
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
    g_self = g_dir = p;
    g_dir.resize(g_dir.find_last_of('\\') + 1);
    g_save = savePath ? savePath : "";
    if (!g_save.empty() && g_save.back() != '\\') g_save += '\\';
    g_log = _fsopen((g_dir + "animate.log").c_str(), "w", _SH_DENYWR);   // readable while the game runs
    // Held for the life of the game: FrostMod sees it and keeps its idle picture off our faces.
    char name[64];
    sprintf_s(name, "Local\\FrostModAnimate-%lu", GetCurrentProcessId());
    CreateMutexA(nullptr, FALSE, name);
    Log("animate v" ANIMATE_VERSION " (%s)", g_self.c_str());
    if (DeleteFileA((g_self + ".old").c_str())) Log("update: removed the previous version");
    const animate::Config plugin = animate::Parse(ReadFile(g_dir + "animate.ini"));
    g_updateOn = plugin.update, g_paintsOn = plugin.paints;
    if (!g_updateOn) Log("update: off ([plugin] update = off in animate.ini)");
    else if (HANDLE h = CreateThread(nullptr, 0, Update, nullptr, 0, nullptr)) CloseHandle(h);
    if (!g_paintsOn) Log("animated paints off ([plugin] paints = off in animate.ini): they show their first frame");
    LoadPaints();
    Log(Hook() ? "on: model screens textured with a frost_custom template show live data; Home opens the menu"
               : "off: the GL hooks did not go in");
    return 1;   // telemetry at 50 Hz: the rpm moves smoothly
}

__declspec(dllexport) void Shutdown() {
    animate_menu::Shutdown();
    MH_DisableHook(MH_ALL_HOOKS);
    std::lock_guard<std::mutex> lk(g_logMu);
    if (g_log) std::fclose(g_log), g_log = nullptr;
}

__declspec(dllexport) void EventInit(void* data, int size) {
    if (!data || size < (int)sizeof(sdk_mxb::SPluginsBikeEvent_t)) return;
    const auto* e = (const sdk_mxb::SPluginsBikeEvent_t*)data;
    const std::string bike(e->m_szBikeID, strnlen(e->m_szBikeID, 100)), track(e->m_szTrackID, strnlen(e->m_szTrackID, 100));
    g_inEvent = true;
    LoadConfig(bike);
    const std::string number = RaceNumber();
    const int pb = PbRead(track + "|" + bike);
    std::lock_guard<std::mutex> lk(g_mu);
    g_laps.reset();
    g_avg.reset();
    g_pbKey = track + "|" + bike;
    g_bike = bike;
    g_laps.set_pb(pb > 0 ? pb / 1000.0 : -1);
    g_tele.redline = e->m_iLimiter > 0 ? e->m_iLimiter : e->m_iMaxRPM;
    g_tele.shift = e->m_iShiftRPM;
    g_tele.number = number;
    g_race = animate::Race{};
    g_mePosOk = false;
}

__declspec(dllexport) void EventDeinit() {
    g_inEvent = false;
    std::lock_guard<std::mutex> lk(g_mu);
    g_race = animate::Race{};
}

// ---- the race, for the leader lights and the pos / gap widgets ----
__declspec(dllexport) void RaceEvent(void*, int) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_race = animate::Race{};
}
__declspec(dllexport) void RaceDeinit() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_race = animate::Race{};
}
__declspec(dllexport) void RaceSession(void* data, int size) {
    if (!data || size < 8) return;
    int32_t s[2];
    std::memcpy(s, data, sizeof(s));
    std::lock_guard<std::mutex> lk(g_mu);
    if (s[0] != g_race.session) Log("race session %d%s", s[0], animate::IsRace(s[0]) ? " (a race: leader lights on the leader)" : "");
    if (s[0] != g_race.session) g_race.order.clear(), g_race.gapMs.clear(), g_race.gapLaps.clear();
    g_race.session = s[0], g_race.state = s[1];
}
__declspec(dllexport) void RaceSessionState(void* data, int size) {
    if (!data || size < 8) return;
    int32_t s[2];
    std::memcpy(s, data, sizeof(s));
    std::lock_guard<std::mutex> lk(g_mu);
    g_race.session = s[0], g_race.state = s[1];
}
__declspec(dllexport) void RaceClassification(void* data, int size, void* array, int elemSize) {
    using H = sdk_mxb::SPluginsRaceClassification_t;
    using E = sdk_mxb::SPluginsRaceClassificationEntry_t;
    if (!data || size < (int)sizeof(H) || !array || elemSize < (int)sizeof(E)) return;
    H h;
    std::memcpy(&h, data, sizeof(h));
    const int n = h.m_iNumEntries < 0 ? 0 : (std::min)(h.m_iNumEntries, 64);
    std::lock_guard<std::mutex> lk(g_mu);
    const int lead = g_race.leader();
    g_race.session = h.m_iSession, g_race.state = h.m_iSessionState;
    g_race.order.clear(), g_race.gapMs.clear(), g_race.gapLaps.clear();
    for (int i = 0; i < n; ++i) {
        E e;
        std::memcpy(&e, (const char*)array + size_t(i) * elemSize, sizeof(e));
        g_race.order.push_back(e.m_iRaceNum), g_race.gapMs.push_back(e.m_iGap), g_race.gapLaps.push_back(e.m_iGapLaps);
    }
    if (g_race.leader() != lead && g_race.leader() >= 0) Log("leader: #%d leads (session %d, %d riders)", g_race.leader(), h.m_iSession, n);
}
__declspec(dllexport) void RaceTrackPosition(int count, void* array, int elemSize) {
    if (!array || count <= 0 || count > 64 || elemSize < (int)sizeof(sdk::TrackPositionPrefix)) return;
    std::unique_lock<std::mutex> lk(g_mu, std::try_to_lock);   // the game's thread, many times a second: never waits
    if (!lk.owns_lock()) return;
    g_race.where.clear();
    float best = 3.0f;
    int me = -1;
    for (int i = 0; i < count; ++i) {
        sdk::TrackPositionPrefix t;
        std::memcpy(&t, (const char*)array + size_t(i) * elemSize, sizeof(t));
        const animate::V3 at{t.m_fPosX, t.m_fPosY, t.m_fPosZ};
        g_race.where.push_back({t.m_iRaceNum, at, t.m_fTrackPos});
        if (g_mePosOk && animate::Dist(at, g_mePos) < best) best = animate::Dist(at, g_mePos), me = t.m_iRaceNum;
    }
    if (me >= 0 && me != g_race.me) Log("leader: we are #%d", me);
    if (me >= 0) g_race.me = me;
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
    g_mePos = animate::V3{d->m_fPosX, d->m_fPosY, d->m_fPosZ}, g_mePosOk = true;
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
        Log("lap %s%s, average %s", animate::Tenths(lap[2] / 1000.0).c_str(), lap[1] ? " (invalid)" : "",
            animate::Tenths(g_avg.value()).c_str());
        if (!g_laps.on_lap(data, size)) return;
        key = g_pbKey, pb = g_laps.pb();
    }
    if (!key.empty()) PbSave(key, pb);
}

}  // extern "C"
